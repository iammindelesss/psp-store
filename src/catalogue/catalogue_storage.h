/*
 * PSP Store - persistent catalogue metadata cache.
 *
 * Stores catalogue metadata (never game files) in a versioned binary file on
 * the Memory Stick. Loading is defensive: a missing file yields an empty
 * catalogue, and a corrupt / unsupported file is rejected without touching
 * the on-disk data. Saving is atomic (temp file + rename) so a crash cannot
 * corrupt an existing valid cache.
 */
#ifndef PSPSTORE_CATALOGUE_STORAGE_H
#define PSPSTORE_CATALOGUE_STORAGE_H

/* base_dir must end with a path separator, e.g. "ms0:/PSP/GAME/PSPSTORE/". */
int catalogue_save(const char *base_dir);   /* 0 on success, -1 on failure */
int catalogue_load(const char *base_dir);   /* 0 on success/empty, -1 corrupt */

#endif /* PSPSTORE_CATALOGUE_STORAGE_H */