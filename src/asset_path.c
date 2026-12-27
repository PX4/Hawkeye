#include "asset_path.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define mkdir_p(path) _mkdir(path)
#else
#include <unistd.h>
#include <limits.h>
#define mkdir_p(path) mkdir(path, 0755)
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

// Cached base directories (set once in asset_path_init)
static char s_user_data[512];    // user-writable data dir
static char s_install_data[512]; // system install dir (compile-time)
static char s_exe_dir[512];      // directory holding the running executable

static int file_exists(const char *path) {
#ifdef _WIN32
    struct _stat st;
    return _stat(path, &st) == 0;
#else
    return access(path, R_OK) == 0;
#endif
}

// Recursively create directories for a file path
static void mkdirs_for_file(const char *filepath) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", filepath);

    // Find last separator
    char *last_sep = strrchr(tmp, '/');
#ifdef _WIN32
    char *last_bsep = strrchr(tmp, '\\');
    if (last_bsep > last_sep) last_sep = last_bsep;
#endif
    if (!last_sep) return;
    *last_sep = '\0';

    // Create each directory component
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/'
#ifdef _WIN32
            || *p == '\\'
#endif
        ) {
            *p = '\0';
            mkdir_p(tmp);
            *p = '/';
        }
    }
    mkdir_p(tmp);
}

// The build copies models/, shaders/, fonts/ etc. next to the binary, so
// resolving against the executable's directory makes a dev build work no
// matter which directory it is launched from.
static void find_exe_dir(char *out, size_t out_size) {
    out[0] = '\0';
#if defined(__linux__)
    char exe[PATH_MAX];
    ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (len <= 0) return;
    exe[len] = '\0';
#elif defined(__APPLE__)
    char raw[PATH_MAX];
    uint32_t raw_size = sizeof(raw);
    if (_NSGetExecutablePath(raw, &raw_size) != 0) return;
    char exe[PATH_MAX];
    if (!realpath(raw, exe)) return;
#else
    return;
#endif
#if defined(__linux__) || defined(__APPLE__)
    char *last_sep = strrchr(exe, '/');
    if (!last_sep) return;
    *last_sep = '\0';
    size_t dir_len = strlen(exe);
    if (dir_len >= out_size) return;  // too long to build asset paths from
    memcpy(out, exe, dir_len + 1);
#endif
}

void asset_path_init(void) {
    s_user_data[0] = '\0';
    s_install_data[0] = '\0';
    find_exe_dir(s_exe_dir, sizeof(s_exe_dir));

#ifdef __APPLE__
    const char *home = getenv("HOME");
    if (home) {
        snprintf(s_user_data, sizeof(s_user_data),
                 "%s/Library/Application Support/hawkeye", home);
    }
#elif defined(_WIN32)
    const char *appdata = getenv("APPDATA");
    if (appdata && appdata[0]) {
        snprintf(s_user_data, sizeof(s_user_data),
                 "%s\\hawkeye", appdata);
    }
#else
    // Linux: XDG_DATA_HOME or ~/.local/share
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && xdg[0]) {
        snprintf(s_user_data, sizeof(s_user_data),
                 "%s/hawkeye", xdg);
    } else {
        const char *home = getenv("HOME");
        if (home) {
            snprintf(s_user_data, sizeof(s_user_data),
                     "%s/.local/share/hawkeye", home);
        }
    }
#endif

#ifdef _WIN32
    // On Windows we ship a portable ZIP: assets live next to hawkeye.exe,
    // so resolve the install dir from the running executable rather than a
    // compile-time CMake path (which encodes a Unix-style /usr layout).
    char exe_path[MAX_PATH];
    DWORD len = GetModuleFileNameA(NULL, exe_path, sizeof(exe_path));
    if (len > 0 && len < sizeof(exe_path)) {
        char *last_sep = strrchr(exe_path, '\\');
        if (last_sep) {
            *last_sep = '\0';
            snprintf(s_install_data, sizeof(s_install_data), "%s", exe_path);
        }
    }
#elif defined(HAWKEYE_INSTALL_DATADIR)
    snprintf(s_install_data, sizeof(s_install_data),
             "%s", HAWKEYE_INSTALL_DATADIR);
#endif
}

// Subpaths that resolved nowhere, so callers silently got raylib's defaults
// (white ground plane, pixel font, missing model). Reported in the HUD.
#define ASSET_MISSING_MAX 16
static char s_missing[ASSET_MISSING_MAX][ASSET_MAX_PATH];
static int s_missing_count;

static void record_missing(const char *subpath) {
    for (int i = 0; i < s_missing_count; i++)
        if (strcmp(s_missing[i], subpath) == 0) return;
    if (s_missing_count < ASSET_MISSING_MAX)
        snprintf(s_missing[s_missing_count++], ASSET_MAX_PATH, "%s", subpath);
}

static int resolve(const char *subpath, char *out, size_t out_size) {
    char candidate[512];

    // 1. User data directory
    if (s_user_data[0]) {
        snprintf(candidate, sizeof(candidate), "%s/%s", s_user_data, subpath);
        if (file_exists(candidate)) {
            snprintf(out, out_size, "%s", candidate);
            return 1;
        }
    }

    // 2. System install directory
    if (s_install_data[0]) {
        snprintf(candidate, sizeof(candidate), "%s/%s", s_install_data, subpath);
        if (file_exists(candidate)) {
            snprintf(out, out_size, "%s", candidate);
            return 1;
        }
    }

    // 3. Next to the executable (build directory / portable layout)
    if (s_exe_dir[0]) {
        snprintf(candidate, sizeof(candidate), "%s/%s", s_exe_dir, subpath);
        if (file_exists(candidate)) {
            snprintf(out, out_size, "%s", candidate);
            return 1;
        }
    }

    // 4. Relative to the working directory (last resort)
    snprintf(out, out_size, "%s", subpath);
    return file_exists(subpath);
}

void asset_path(const char *subpath, char *out, size_t out_size) {
    if (!resolve(subpath, out, out_size)) record_missing(subpath);
}

void asset_path_optional(const char *subpath, char *out, size_t out_size) {
    resolve(subpath, out, out_size);
}

int asset_missing_count(void) {
    return s_missing_count;
}

const char *asset_missing(int i) {
    return (i >= 0 && i < s_missing_count) ? s_missing[i] : NULL;
}

void asset_write_path(const char *subpath, char *out, size_t out_size) {
    if (s_user_data[0]) {
        snprintf(out, out_size, "%s/%s", s_user_data, subpath);
        mkdirs_for_file(out);
    } else {
        // Fallback to relative path
        snprintf(out, out_size, "%s", subpath);
    }
}
