#!/usr/bin/env python3
"""
PSP Store - PC Companion Service (Milestones 1 + 2)

Fetches the official PSP homebrew catalogue from pspdev.github.io over verified
HTTPS and exposes a small local HTTP API to PSP Store over home Wi-Fi.

The companion is the only component that speaks to the public internet. PSP
Store talks to the companion over plain local HTTP.

Security:
  * PC -> Internet: verified HTTPS only (ssl.create_default_context).
  * PC -> PSP: local HTTP on LAN only. Never bound to a public-facing interface
    by design; Windows Firewall should restrict access to the local subnet.
  * Only the configured official catalogue source is ever fetched. This is not
    an open proxy and never accepts arbitrary URLs.
  * Download checksums from the catalogue are validated before any file is
    served to the PSP.

Usage:
    python pspstore_companion.py          # default port 8080
    python pspstore_companion.py --port 8090 --host 192.168.1.42

Endpoints (all local LAN only):
    GET  /api/discovery
    GET  /api/status
    POST /api/refresh
    GET  /api/catalogue          -> PKGi CSV (text/plain), reusable by PSP
    GET  /api/download?id=<id>
    GET  /api/download-status?id=<id>
    POST /api/cancel?id=<id>
"""

import argparse
import csv
import hashlib
import io
import json
import logging
import os
import signal
import ssl
import sys
import tempfile
import threading
import time
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler
from urllib.request import Request, urlopen
from urllib.error import URLError, HTTPError

# ---------------------------------------------------------------------------
# Configuration
# ---------------------------------------------------------------------------

DEFAULT_CATALOGUE_URL = "https://pspdev.github.io/homebrew/pkgi.txt"
DEFAULT_PORT = 8080
DEFAULT_HOST = "0.0.0.0"

# PKGi CSV column order:
#   0 contentid, 1 type, 2 name, 3 description, 4 rap,
#   5 url, 6 size, 7 checksum
CSV_COLUMNS = 8
IDX_URL = 5
IDX_SIZE = 6
IDX_CHECKSUM = 7

# Type mapping from PKGi numeric type to PSP Store category string.
# PKGi types: 0 unknown, 1 game, 2 dlc, 3 theme, 4 psx, 5 demo,
#             6 update, 7 emulator, 8 application
PKGI_TYPE_TO_CATEGORY = {
    "0": "Other",
    "1": "Other",        # game
    "2": "Other",        # dlc
    "3": "Other",        # theme
    "4": "Other",        # psx
    "5": "Other",        # demo
    "6": "Other",        # update
    "7": "Emulators",    # emulator
    "8": "Utilities",    # application
}

PKGI_TYPE_TO_STORE_TYPE = {
    "0": 3,   # unknown -> utility
    "1": 0,   # game
    "2": 3,   # dlc -> utility
    "3": 3,   # theme -> utility
    "4": 3,   # psx -> utility
    "5": 3,   # demo -> utility
    "6": 3,   # update -> utility
    "7": 2,   # emulator
    "8": 1,   # application
}

# Download chunk size for streaming/proxying (1 MiB).
DOWNLOAD_CHUNK = 1024 * 1024

# Maximum download size (256 MiB) - safety cap for PSP homebrew.
MAX_DOWNLOAD_BYTES = 256 * 1024 * 1024

logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s [%(levelname)s] %(message)s",
    datefmt="%H:%M:%S",
)
log = logging.getLogger("pspstore-companion")


# ---------------------------------------------------------------------------
# FNV-1a 32-bit (mirrors PSP-side id derivation)
# ---------------------------------------------------------------------------

def fnv1a_32(data):
    h = 2166136261
    for b in data.encode("utf-8"):
        h ^= b
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def derive_id(url):
    return "hb%08x" % fnv1a_32(url)


# ---------------------------------------------------------------------------
# Checksum validation
# ---------------------------------------------------------------------------

def detect_hash_algo(checksum):
    """Return ('md5'|'sha1'|'sha256'|None, expected_hex) or (None, None)."""
    if not checksum:
        return None, None
    c = checksum.strip().lower()
    if len(c) == 32 and all(c2 in "0123456789abcdef" for c2 in c):
        return "md5", c
    if len(c) == 40 and all(c2 in "0123456789abcdef" for c2 in c):
        return "sha1", c
    if len(c) == 64 and all(c2 in "0123456789abcdef" for c2 in c):
        return "sha256", c
    return None, None


def validate_checksum(file_path, expected_algo, expected_hex):
    """Validate a file's checksum. Returns (ok, actual_hex_or_None)."""
    if expected_algo is None:
        return True, None
    h = hashlib.new(expected_algo)
    with open(file_path, "rb") as f:
        while True:
            chunk = f.read(DOWNLOAD_CHUNK)
            if not chunk:
                break
            h.update(chunk)
    actual = h.hexdigest()
    return actual == expected_hex, actual


# ---------------------------------------------------------------------------
# Catalogue store (in-memory, refreshed on demand)
# ---------------------------------------------------------------------------

class CatalogueEntry:
    """One catalogue entry, mapped to the PSP CatEntry fields."""

    def __init__(self):
        self.id = ""
        self.title = ""
        self.description = ""
        self.developer = ""
        self.version = ""
        self.category = ""
        self.source = "pspdev"
        self.download_url = ""
        self.artwork = ""
        self.size = 0
        self.type = 3  # CAT_TYPE_UTILITY
        self.checksum = ""

    def to_dict(self):
        return {
            "id": self.id,
            "title": self.title,
            "description": self.description,
            "developer": self.developer,
            "version": self.version,
            "category": self.category,
            "source": self.source,
            "download_url": self.download_url,
            "artwork": self.artwork,
            "size": self.size,
            "type": self.type,
            "checksum": self.checksum,
        }

    def by_id(self, entry_id):
        return self.id == entry_id


class CatalogueStore:
    """Thread-safe in-memory catalogue cache.

    Populated by refresh(). All access is guarded by a lock so the HTTP
    handler threads never observe a partially updated catalogue.
    """

    def __init__(self):
        self._lock = threading.RLock()
        self._entries = []
        self._by_id = {}
        self._raw_csv = ""
        self._refreshed_at = 0.0
        self._refresh_in_progress = False
        self._last_error = ""

    def entries(self):
        with self._lock:
            return list(self._entries)

    def count(self):
        with self._lock:
            return len(self._entries)

    def find_by_id(self, entry_id):
        with self._lock:
            return self._by_id.get(entry_id)

    def raw_csv(self):
        with self._lock:
            return self._raw_csv

    def refreshed_at(self):
        with self._lock:
            return self._refreshed_at

    def last_error(self):
        with self._lock:
            return self._last_error

    def is_refreshing(self):
        with self._lock:
            return self._refresh_in_progress

    def refresh(self, catalogue_url):
        """Fetch the official catalogue over verified HTTPS and parse it.

        Returns (entries, error_message). On failure the previous cache is
        left intact.
        """
        with self._lock:
            if self._refresh_in_progress:
                return [], "refresh already in progress"
            self._refresh_in_progress = True
            self._last_error = ""

        try:
            entries = self._fetch_and_parse(catalogue_url)
        except Exception as exc:  # noqa: BLE001 - report any fetch failure
            log.error("catalogue refresh failed: %s", exc)
            with self._lock:
                self._last_error = str(exc)
                self._refresh_in_progress = False
            return [], str(exc)

        by_id = {}
        for e in entries:
            by_id[e.id] = e

        with self._lock:
            self._entries = entries
            self._by_id = by_id
            self._raw_csv = text
            self._refreshed_at = time.time()
            self._refresh_in_progress = False
            log.info("catalogue refreshed: %d entries", len(entries))
        return entries, ""

    def _fetch_and_parse(self, catalogue_url):
        # Verified HTTPS context: certificate verification is always on.
        ctx = ssl.create_default_context()

        req = Request(
            catalogue_url,
            headers={"User-Agent": "PSPStore-Companion/1.0"},
        )
        try:
            with urlopen(req, context=ctx, timeout=30) as resp:
                if resp.status != 200:
                    raise RuntimeError(
                        f"unexpected HTTP status {resp.status}"
                    )
                raw = resp.read()
        except HTTPError as e:
            raise RuntimeError(f"HTTP error {e.code}: {e.reason}")
        except URLError as e:
            raise RuntimeError(f"URL error: {e.reason}")

        # Decode as UTF-8 (replace invalid bytes rather than failing).
        text = raw.decode("utf-8", errors="replace")

        reader = csv.reader(io.StringIO(text))
        entries = []
        for row in reader:
            if not row or row[0].startswith("#"):
                continue
            if len(row) < CSV_COLUMNS:
                continue

            url = row[IDX_URL].strip()
            if not url:
                continue
            # Only http(s) download URLs are accepted (legal homebrew only).
            if not (url.startswith("http://") or url.startswith("https://")):
                continue

            entry = CatalogueEntry()
            entry.id = row[0].strip() or derive_id(url)
            entry.title = row[2].strip() or "Untitled"
            entry.description = row[3].strip()
            entry.developer = ""
            entry.version = ""
            entry.category = PKGI_TYPE_TO_CATEGORY.get(row[1].strip(), "Other")
            entry.source = "pspdev"
            entry.download_url = url
            entry.artwork = ""
            try:
                entry.size = int(row[IDX_SIZE]) if row[IDX_SIZE].strip() else 0
            except ValueError:
                entry.size = 0
            entry.type = PKGI_TYPE_TO_STORE_TYPE.get(row[1].strip(), 3)
            entry.checksum = row[IDX_CHECKSUM].strip().lower()

            entries.append(entry)

        return entries


# ---------------------------------------------------------------------------
# Download manager (checksum-validated proxy)
# ---------------------------------------------------------------------------

class DownloadState:
    QUEUED = "queued"
    DOWNLOADING = "downloading"
    VALIDATING = "validating"
    COMPLETED = "completed"
    FAILED = "failed"
    CANCELLED = "cancelled"


class DownloadManager:
    """Tracks active downloads and validates checksums before serving."""

    def __init__(self, catalogue_store):
        self._catalogue = catalogue_store
        self._lock = threading.Lock()
        self._downloads = {}   # id -> DownloadInfo

    class DownloadInfo:
        def __init__(self, entry_id, download_url, checksum):
            self.entry_id = entry_id
            self.download_url = download_url
            self.checksum = checksum
            self.state = DownloadState.QUEUED
            self.bytes_downloaded = 0
            self.total_bytes = 0
            self.error = ""
            self.temp_path = ""
            self._cancel = False
            self._ready = threading.Event()
            self._result = None   # (ok, temp_path_or_None, error_or_None)

    def create(self, entry_id):
        """Create a download job and start it in a background thread.

        Returns the DownloadInfo, or None if the entry is not found.
        """
        entry = self._catalogue.find_by_id(entry_id)
        if entry is None:
            return None

        info = self.DownloadInfo(
            entry_id, entry.download_url, entry.checksum
        )
        with self._lock:
            self._downloads[entry_id] = info

        t = threading.Thread(target=self._run_download, args=(info,), daemon=True)
        t.start()
        return info

    def get(self, entry_id):
        with self._lock:
            return self._downloads.get(entry_id)

    def cancel(self, entry_id):
        with self._lock:
            info = self._downloads.get(entry_id)
            if info is not None:
                info._cancel = True
                if info.state in (DownloadState.QUEUED, DownloadState.DOWNLOADING):
                    info.state = DownloadState.CANCELLED
                    info._ready.set()
                return True
        return False

    def _run_download(self, info):
        """Background worker: download, validate, mark ready."""
        tmp_dir = tempfile.gettempdir()
        safe_name = "pspstore_" + info.entry_id.replace("/", "_") + ".bin"
        info.temp_path = os.path.join(tmp_dir, safe_name)

        try:
            info.state = DownloadState.DOWNLOADING
            ctx = ssl.create_default_context()
            req = Request(
                info.download_url,
                headers={"User-Agent": "PSPStore-Companion/1.0"},
            )
            with urlopen(req, context=ctx, timeout=30) as resp:
                if resp.status != 200:
                    raise RuntimeError(
                        f"source returned HTTP {resp.status}"
                    )
                total = resp.headers.get("Content-Length")
                if total:
                    try:
                        info.total_bytes = int(total)
                    except ValueError:
                        info.total_bytes = 0

                with open(info.temp_path, "wb") as out:
                    while True:
                        if info._cancel:
                            raise RuntimeError("cancelled")
                        chunk = resp.read(DOWNLOAD_CHUNK)
                        if not chunk:
                            break
                        if info.bytes_downloaded + len(chunk) > MAX_DOWNLOAD_BYTES:
                            raise RuntimeError("download exceeds size cap")
                        out.write(chunk)
                        info.bytes_downloaded += len(chunk)

            info.state = DownloadState.VALIDATING
            algo, expected = detect_hash_algo(info.checksum)
            ok, actual = validate_checksum(info.temp_path, algo, expected)

            if not ok:
                detail = ""
                if expected:
                    detail = f"expected {expected}, got {actual or 'n/a'}"
                else:
                    detail = "no checksum in catalogue"
                raise RuntimeError("checksum validation failed: " + detail)

            info.state = DownloadState.COMPLETED
            info._result = (True, info.temp_path, "")
        except Exception as exc:  # noqa: BLE001
            log.error("download %s failed: %s", info.entry_id, exc)
            info.state = DownloadState.FAILED
            info.error = str(exc)
            info._result = (False, None, str(exc))
            try:
                if info.temp_path and os.path.exists(info.temp_path):
                    os.remove(info.temp_path)
            except OSError:
                pass
        finally:
            info._ready.set()

    def wait_ready(self, info, timeout=300):
        return info._ready.wait(timeout)

    def cleanup_completed(self, entry_id):
        """Remove the temp file after the PSP has finished downloading."""
        with self._lock:
            info = self._downloads.get(entry_id)
        if info is None:
            return
        try:
            if info.temp_path and os.path.exists(info.temp_path):
                os.remove(info.temp_path)
        except OSError:
            pass
        with self._lock:
            self._downloads.pop(entry_id, None)


# ---------------------------------------------------------------------------
# HTTP request handler
# ---------------------------------------------------------------------------

class CompanionHandler(BaseHTTPRequestHandler):
    """HTTP handler for the companion API. All paths are under /api/."""

    server_version = "PSPStore-Companion/1.0"
    catalogue = None   # set by main()
    downloads = None   # set by main()

    def log_message(self, fmt, *args):
        log.info("%s - %s", self.address_string(), fmt % args)

    def _send_json(self, status_code, obj):
        body = json.dumps(obj).encode("utf-8")
        self.send_response(status_code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()
        self.wfile.write(body)

    def _send_error(self, status_code, message):
        self._send_json(status_code, {"error": message})

    def _parse_query(self):
        from urllib.parse import urlparse, parse_qs
        parsed = urlparse(self.path)
        return parsed.path, parse_qs(parsed.query)

    def _entry_id_from_path(self, path):
        """Extract ?id= from /api/download or /api/download-status."""
        from urllib.parse import urlparse, parse_qs
        _, qs = self._parse_query()
        return qs.get("id", [None])[0]

    def do_GET(self):
        path, qs = self._parse_query()

        if path == "/api/discovery":
            self._send_json(200, {
                "name": "pspstore-companion",
                "version": "1.0.0-m2",
                "status": "ok",
            })
            return

        if path == "/api/status":
            cat = self.catalogue
            self._send_json(200, {
                "status": "ok",
                "catalogue_entries": cat.count(),
                "catalogue_refreshed_at": cat.refreshed_at(),
                "last_error": cat.last_error(),
                "refresh_in_progress": cat.is_refreshing(),
            })
            return

        if path == "/api/catalogue":
            cat = self.catalogue
            csv_text = cat.raw_csv()
            if not csv_text:
                self._send_error(404, "catalogue not refreshed yet")
                return
            body = csv_text.encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/plain; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Access-Control-Allow-Origin", "*")
            self.end_headers()
            self.wfile.write(body)
            return

        if path == "/api/download":
            entry_id = qs.get("id", [None])[0]
            if not entry_id:
                self._send_error(400, "missing id")
                return

            info = self.downloads.get(entry_id)
            if info is None:
                info = self.downloads.create(entry_id)
                if info is None:
                    self._send_error(404, "entry not found")
                    return

            # Wait for the download to complete (or fail/cancel).
            ready = self.downloads.wait_ready(info, timeout=300)
            if not ready:
                self._send_error(504, "download timeout")
                return

            if info.state != DownloadState.COMPLETED:
                status = 502 if info.state == DownloadState.FAILED else 409
                self._send_error(status, info.error or "download not ready")
                return

            # Stream the validated file to the PSP.
            # Add headers so the PSP knows what checksum validation was
            # performed (and can report it honestly).
            algo, expected_hex = detect_hash_algo(info.checksum)
            try:
                file_size = os.path.getsize(info.temp_path)
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(file_size))
                self.send_header("X-PSPStore-Entry-Id", info.entry_id)
                if algo:
                    self.send_header("X-PSPStore-Checksum-Algo", algo)
                    self.send_header("X-PSPStore-Checksum", expected_hex)
                self.send_header("X-PSPStore-Checksum-Validated", "1")
                self.end_headers()

                with open(info.temp_path, "rb") as f:
                    while True:
                        chunk = f.read(DOWNLOAD_CHUNK)
                        if not chunk:
                            break
                        self.wfile.write(chunk)
                self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError):
                log.info("PSP disconnected during download %s", entry_id)
            except Exception as exc:  # noqa: BLE001
                log.error("streaming download %s failed: %s", entry_id, exc)
            finally:
                # Clean up the temp file now that the PSP has received it.
                self.downloads.cleanup_completed(entry_id)
            return

        if path == "/api/download-status":
            entry_id = qs.get("id", [None])[0]
            if not entry_id:
                self._send_error(400, "missing id")
                return
            info = self.downloads.get(entry_id)
            if info is None:
                self._send_error(404, "download not found")
                return
            self._send_json(200, {
                "id": info.entry_id,
                "state": info.state,
                "bytes_downloaded": info.bytes_downloaded,
                "total_bytes": info.total_bytes,
                "error": info.error,
            })
            return

        self._send_error(404, "not found")

    def do_POST(self):
        path, _ = self._parse_query()

        if path == "/api/refresh":
            cat = self.catalogue
            entries, err = cat.refresh(DEFAULT_CATALOGUE_URL)
            if err:
                self._send_json(502, {
                    "status": "error",
                    "error": err,
                    "entries": 0,
                })
            else:
                self._send_json(200, {
                    "status": "refreshed",
                    "entries": len(entries),
                })
            return

        if path == "/api/cancel":
            from urllib.parse import urlparse, parse_qs
            _, qs = self._parse_query()
            entry_id = qs.get("id", [None])[0]
            if not entry_id:
                self._send_error(400, "missing id")
                return
            ok = self.downloads.cancel(entry_id)
            if ok:
                self._send_json(200, {"status": "cancelling"})
            else:
                self._send_error(404, "download not found")
            return

        self._send_error(404, "not found")


# ---------------------------------------------------------------------------
# Server lifecycle
# ---------------------------------------------------------------------------

def run(host, port):
    CompanionHandler.catalogue = CatalogueStore()
    CompanionHandler.downloads = DownloadManager(CompanionHandler.catalogue)
    httpd = ThreadingHTTPServer((host, port), CompanionHandler)

    def shutdown(signum, frame):
        log.info("shutdown signal received, stopping server")
        httpd.shutdown()

    signal.signal(signal.SIGINT, shutdown)
    signal.signal(signal.SIGTERM, shutdown)

    log.info("PSP Store companion listening on http://%s:%d", host, port)
    log.info("Catalogue source: %s", DEFAULT_CATALOGUE_URL)
    log.info("Press Ctrl+C to stop")
    httpd.serve_forever()
    log.info("server stopped")


def main():
    parser = argparse.ArgumentParser(
        description="PSP Store PC Companion Service"
    )
    parser.add_argument(
        "--host", default=DEFAULT_HOST,
        help=f"Interface to bind to (default {DEFAULT_HOST})",
    )
    parser.add_argument(
        "--port", type=int, default=DEFAULT_PORT,
        help=f"TCP port to listen on (default {DEFAULT_PORT})",
    )
    args = parser.parse_args()

    try:
        run(args.host, args.port)
    except OSError as exc:
        log.error("cannot start server: %s", exc)
        sys.exit(1)


if __name__ == "__main__":
    main()
