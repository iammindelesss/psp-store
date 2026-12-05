# PSP Store - PC Companion Service

A small companion application that runs on your Windows PC and bridges PSP Store
to the official PSP homebrew catalogue.

## Why this exists

The PSP's built-in HTTPS stack (`sceHttp`) cannot complete TLS handshakes with
modern websites (they require TLS 1.2/1.3, which the PSP cannot negotiate).
Instead of connecting PSP Store directly to `pspdev.github.io`, PSP Store
connects to this companion running on your PC. The companion fetches the
catalogue over verified HTTPS and serves it to PSP Store over plain local HTTP.

## Security model

| Connection | Protection |
|------------|-----------|
| Companion <-> Internet | Verified HTTPS (Python `ssl.create_default_context`, certificate verification always on) |
| Companion <-> PSP Store | Plain local HTTP over your home Wi-Fi (LAN only) |

- The companion fetches **only** `https://pspdev.github.io/homebrew/pkgi.txt` —
  it is not an open proxy and never accepts arbitrary URLs.
- Download checksums from the catalogue are validated before any file is served
  to the PSP (Milestone 2+).
- The companion must not be exposed to the public internet. See Firewall below.

## Requirements

- Windows 10 or 11
- Python 3.8+ (standard library only — no `pip install` needed)
- PSP and PC on the same Wi-Fi network

## Quick start

### Option A: Run directly with Python

```cmd
cd companion
python pspstore_companion.py
```

The service will print something like:

```
[INFO] PSP Store companion listening on http://0.0.0.0:8080
[INFO] Catalogue source: https://pspdev.github.io/homebrew/pkgi.txt
[INFO] Press Ctrl+C to stop
```

### Option B: One-click launcher

Double-click `launch.bat` (created below) to open a console window and start
the companion.

### Option C: Packaged executable (optional)

If you want a standalone `.exe` with no Python dependency:

```cmd
pip install pyinstaller
pyinstaller --onefile --name pspstore-companion pspstore_companion.py
```

The `.exe` will be in `dist/pspstore-companion.exe`.

## Configure PSP Store

On your PSP, open PSP Store -> Settings:

1. **PC Companion IP**: Enter your PC's local IP address (e.g. `192.168.1.42`).
   Find it with `ipconfig` in Command Prompt (look for the Wi-Fi adapter's
   IPv4 address).
2. **Use PC Companion**: Enable this toggle.
3. Back in Settings, select **Refresh Catalogue**. PSP Store will ask the
   companion for the catalogue instead of connecting directly to the internet.

The companion console will show each request as PSP Store polls it.

## Firewall

The companion listens on port **8080** (configurable with `--port`).

Windows Firewall may block inbound connections to the companion. To allow PSP
Store to reach it:

1. Open **Windows Defender Firewall with Advanced Security**.
2. **Inbound Rules** -> **New Rule** -> **Port** -> **TCP** -> **8080**.
3. **Allow the connection**.
4. Scope: restrict **Remote IP address** to your local subnet (e.g.
   `192.168.1.0/24`) so the companion is **not** reachable from the internet.

Do not open port 8080 to public networks.

## API reference

All endpoints are relative to `http://<pc-ip>:8080/api/`.

| Method | Path | Description |
|--------|------|-------------|
| GET | `/discovery` | Companion identity and version |
| GET | `/status` | Connection status, entry count, last refresh |
| POST | `/refresh` | Fetch catalogue from official source via verified HTTPS |
| GET | `/catalogue?offset=0&limit=100` | Paginated catalogue entries (JSON) |
| GET | `/download?id=<id>` | Stream a catalogue entry file (checksum-validated proxy) |
| GET | `/download-status?id=<id>` | Download progress |
| POST | `/cancel?id=<id>` | Cancel active download |

Download endpoints are part of Milestone 2.

## Logs

The companion logs all requests and errors to the console. Leave the console
window open while using PSP Store.

## Stopping

Press **Ctrl+C** in the companion console window, or close the window.
