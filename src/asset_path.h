#ifndef ASSET_PATH_H
#define ASSET_PATH_H

#include <stddef.h>

// Maximum length for any asset path (including null terminator).
#define ASSET_MAX_PATH 512

// Initialize asset path resolution. Call once at startup.
void asset_path_init(void);

// Resolve an asset subpath (e.g. "models/px4_quadrotor.obj") to a full path.
// Writes into caller-provided buffer. Search order:
//   macOS:   ~/Library/Application Support/hawkeye/<subpath>
//   Linux:   $XDG_DATA_HOME/hawkeye/<subpath>
//   Windows: %APPDATA%\hawkeye\<subpath>
//   Then:    HAWKEYE_INSTALL_DATADIR/<subpath>  (Unix install prefix)
//            or <exe_dir>/<subpath>             (Windows portable layout)
//   Then:    <exe_dir>/<subpath>                (build dir, Linux/macOS)
//   Then:    ./<subpath>                        (working-directory fallback)
void asset_path(const char *subpath, char *out, size_t out_size);

// Like asset_path(), but for assets the caller can do without (e.g. the
// terrain texture, which is regenerated when absent): not recorded as missing.
void asset_path_optional(const char *subpath, char *out, size_t out_size);

// Assets asset_path() could not find anywhere, in the order first requested.
int asset_missing_count(void);
const char *asset_missing(int i);

// Get a writable path for an asset (for generated files like terrain texture).
// Always returns the user data directory path, creating directories as needed.
//   macOS:   ~/Library/Application Support/hawkeye/<subpath>
//   Linux:   $XDG_DATA_HOME/hawkeye/<subpath>
//   Windows: %APPDATA%\hawkeye\<subpath>
void asset_write_path(const char *subpath, char *out, size_t out_size);

#endif
