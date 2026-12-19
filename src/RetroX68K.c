/*
 * RetroX68K launcher (UI / packaging layer only)
 *
 * Private research. Contains NO game assets, NO ROMs, NO disk images;
 * the player supplies their own. Engine is external:
 * engines\neetan.exe (neetandev/neetan fork, BSD-3, in engine-src/).
 *
 *   RetroX68K.exe          this launcher
 *   RetroX68K.ini          F2 settings (user data; updates keep it)
 *   GAME\<CODE>\           user-supplied floppy / .hdf images
 *   Info\<CODE>.ini/.jpg   title / per-game settings + cover
 *   engines\roms\x68k\     user-supplied IPL + CGROM
 *   engines\roms\mt32\     user-supplied MT-32 ROMs
 *   saves\<CODE>\          save data
 *
 * Menu: Up/Down select, Enter start, F1 aux (import helper),
 * F2 settings, F3 language, F4 help, F5 rescan, Esc quit.
 * F1 explains drag-and-drop import: dropping an old folder / zip /
 * disk file on the main window runs Aux\aux.py, then rescans.
 * With no game media detected at startup the aux window opens
 * directly. Disk swapping is done with the
 * mount window / right side-bar panel buttons (Next / Eject).
 * F2 first row is a two-tier preset (high/efficiency, efficiency
 * by default for low-speed PCs); boot warp is fastest in the
 * efficiency tier (auto warp, original filter). X68000 only has
 * two meaningful groups, so no balanced middle tier (Chang
 * 2026-12-17 corrected the three-tier copy from Flight).
 *
 * Build (Windows exe, cross-compile): ./build.sh
 * Native self-test: cc -O2 -o /tmp/retrox68k-test src/RetroX68K.c
 *                   && /tmp/retrox68k-test <root>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdint.h>
#include <time.h>
#include <stdarg.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h> /* mount-window IPC client (127.0.0.1) */
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h> /* F2 MIDI device dropdown enumeration */
#include <commdlg.h>  /* mount-window / F2 file picker */
#include <shellapi.h> /* CommandLineToArgvW */
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define RX_MAX_GAMES 128
#define RX_MAX_DISKS 16
#define RX_MAX_HDDS 2
#define RX_MAX_UNSUPPORTED 4
#define RX_PATH 1024
static char g_root_known[RX_PATH]; /* install root, for ROM availability */
#define RX_COMMAND 32768
#define RX_MAX_ZIPS 4
#define RX_MAX_ZIP_ENTRIES 64
#define RX_ZIP_MAX_FILE_BYTES (1024ull * 1024ull * 1024ull)
#define RX_ZIP_MAX_ENTRY_BYTES (640ull * 1024ull * 1024ull)
#define RX_ZIP_MAX_TOTAL_BYTES (1024ull * 1024ull * 1024ull)

typedef struct {
    char midi_device[128]; /* substring matched by engine, default USB MIDI */
    char midi_in_device[128]; /* F2 MIDI In, default "None" = open nothing */
    char midi_mode[16];    /* external | mt32 | off | internal */
    char machine[64];      /* x68000, passed as --machine */
    int boot_warp;         /* legacy mirror of load_accel auto/boot */
    char load_accel[16];   /* off|auto|boot|manual (F2 載入加速) */
    char language[16];     /* zh-TW|en|ja (F3, main header告知) */
    char filter[24];       /* original | bilinear | pixelart | crt */
    /* CRT filter (SSF2T-style, Retro F2): scan/curve percent 0..100,
       mask/glow/vignette on/off. Defaults 60/30/on/on/on. */
    int crt_scan;
    int crt_curve;
    int crt_mask;
    int crt_glow;
    int crt_vignette;
    int perf_tier;         /* F2 建議檔位 0 high|1 efficiency (default)
                              |2 custom (rows micro-adjusted) */
    int mount_window;      /* F2 mount window shown at start, default
                              off in UI mode (minimized resident);
                              no-UI direct launch shows it */
    char last_game[64];    /* LastGame= menu selection remembered (code) */
    int last_scroll;       /* LastScroll= list top index remembered */
} RxSettings;

typedef struct {
    char code[64];
    char title[256];
    char dir[RX_PATH];
    char disks[RX_MAX_DISKS][RX_PATH]; /* floppies only, in Disk 1..N order */
    int ndisk;
    char hdds[RX_MAX_HDDS][RX_PATH];   /* headerless X68000 .hdf only */
    int hdd_present[RX_MAX_HDDS];
    int nhdd;
    int hdd_scan_disabled; /* Info Hdd=none/off: never auto-scan .hdf */
    char unsupported[RX_MAX_UNSUPPORTED][RX_PATH]; /* e.g. PC-98 .hdi */
    int nunsupported;
    char machine[64];      /* per-game override, "" = use global */
    char midi_device[128]; /* per-game override, "" = use global */
    char midi_mode[16];    /* per-game MidiMode= external|mt32|off|internal, "" = global */
    char joypad[16];       /* per-game Joypad= md6|2button, "" = engine default */
    int mouse_capture;     /* -1 = built-in default, 0/1 = Info MouseCapture= */
    int boot_warp;         /* -1 = built-in/F2, 0/1 = Info BootWarp= */
    char load_accel[16];   /* Info LoadAccel= override, "" = F2 global */
    char desc[512];        /* Info Description= (zh-TW game intro) */
    char desc_en[512];     /* Info DescriptionEn= */
    char desc_ja[512];     /* Info DescriptionJa= */
    char filter[24];       /* per-game Filter= override, "" = use F2 global */
    /* Per-game CRT overrides (Info CrtScan= etc.), -1 = use F2 global. */
    int crt_scan, crt_curve, crt_mask, crt_glow, crt_vignette;
    char cover[RX_PATH];
    int has_cover;
    /* ZIP collection media. disks[]/hdds[] point at the persistent cache
       working copies under saves\<CODE>\media\, never inside the zip. */
    char zip_paths[RX_MAX_ZIPS][RX_PATH];
    char zip_cache_dirs[RX_MAX_ZIPS][RX_PATH];
    char zip_sha256[RX_MAX_ZIPS][65];
    int zip_changed_modified[RX_MAX_ZIPS];
    int nzip;
    int zip_explicit;       /* MediaZip=/Zip= was given in Info */
    int zip_use_floppies;   /* zip floppies contribute to disks[] */
    int zip_use_hdds;       /* zip .hdf entries contribute to hdds[] */
    int zip_ignored_entries;
    char zip_error[512];
    /* Per-slot HDD source (F2/Info): auto-scan, an explicit HDF/HDI
       image (Hdd1=/Hdd2=), or explicitly none. */
    char hdd_explicit[RX_MAX_HDDS][RX_PATH];
    int hdd_explicit_none[RX_MAX_HDDS];
    int hdd_slot_locked[RX_MAX_HDDS];
    char year[16];           /* Info Year=, built-in for known titles */
    char company[64];        /* Info Company=/Publisher=, built-in ditto */
    int has_save;            /* saves\<CODE>\ holds save data (scan) */
    int status;              /* RX_ST_* badge, computed at scan time */
    int status_reason;       /* RX_SR_* why not playable, for next step */
} RxGame;
/* Status: playable only when media, engine, BIOS and (in mt32
   mode) MT-32 ROMs are all present. */
#define RX_ST_PLAYABLE 0
#define RX_ST_NO_MEDIA 1
#define RX_ST_NOT_READY 2
#define RX_SR_NONE 0
#define RX_SR_MEDIA 1      /* no image in GAME\\<CODE>\\ yet */
#define RX_SR_ENGINE 2     /* engines\neetan.exe missing */
#define RX_SR_BIOS 3       /* engines\roms\x68k\ incomplete */
#define RX_SR_MT32 4       /* mt32 mode but ROM pair missing */
#define RX_SR_FILE 5       /* a listed media file is missing */

/* ---------- small string helpers (UTF-8 throughout) ---------- */
static void rx_copy(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    size_t n = strlen(src ? src : "");
    if (n >= cap) n = cap - 1;
    memcpy(dst, src ? src : "", n);
    dst[n] = 0;
}
static void rx_join(char *dst, size_t cap, const char *a, const char *b) {
    /* join with backslash (Windows layout); POSIX test accepts it too via
       the test fixture using the same separator translation below) */
    size_t la = strlen(a);
    const char *sep = (la && (a[la - 1] == '\\' || a[la - 1] == '/')) ? "" : "\\";
    snprintf(dst, cap, "%s%s%s", a, sep, b);
}
#ifndef _WIN32
/* POSIX test only: translate backslashes to slashes for filesystem access */
static void rx_native(char *p) { for (; *p; p++) if (*p == '\\') *p = '/'; }
#endif

/* ---------- UTF-8 filesystem helpers ---------- */
#ifdef _WIN32
static void rx_widen(const char *u, wchar_t *w, size_t cap) {
    if (!cap) return;
    w[0] = 0;
    MultiByteToWideChar(CP_UTF8, 0, u ? u : "", -1, w, (int)cap);
}
#endif
static FILE *rx_fopen(const char *path, const char *mode) {
#ifdef _WIN32
    wchar_t w[RX_PATH], wm[16];
    rx_widen(path, w, RX_PATH);
    rx_widen(mode, wm, 16);
    return _wfopen(w, wm);
#else
    char p[RX_PATH];
    rx_copy(p, sizeof p, path);
    rx_native(p);
    return fopen(p, mode);
#endif
}
static int rx_stat_path(const char *path, uint64_t *size, int *is_dir) {
#ifdef _WIN32
    wchar_t w[RX_PATH];
    rx_widen(path, w, RX_PATH);
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(w, GetFileExInfoStandard, &d)) return 0;
    if (is_dir) *is_dir = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (size) *size = ((uint64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow;
    return 1;
#else
    char p[RX_PATH];
    rx_copy(p, sizeof p, path);
    rx_native(p);
    struct stat st;
    if (stat(p, &st) != 0) return 0;
    if (is_dir) *is_dir = S_ISDIR(st.st_mode);
    if (size) *size = st.st_size > 0 ? (uint64_t)st.st_size : 0;
    return 1;
#endif
}
static int rx_file_exists(const char *path) {
    int is_dir = 1;
    return rx_stat_path(path, NULL, &is_dir) && !is_dir;
}
static int rx_dir_exists(const char *path) {
    int is_dir = 0;
    return rx_stat_path(path, NULL, &is_dir) && is_dir;
}
static int rx_mkdir_one(const char *path) {
    if (rx_dir_exists(path)) return 1;
#ifdef _WIN32
    wchar_t w[RX_PATH];
    rx_widen(path, w, RX_PATH);
    return CreateDirectoryW(w, NULL) || rx_dir_exists(path);
#else
    char p[RX_PATH];
    rx_copy(p, sizeof p, path);
    rx_native(p);
    return mkdir(p, 0777) == 0 || rx_dir_exists(path);
#endif
}
static int rx_mkdir_p(const char *path) {
    char buf[RX_PATH];
    rx_copy(buf, sizeof buf, path);
    size_t n = strlen(buf);
    while (n > 1 && (buf[n - 1] == '\\' || buf[n - 1] == '/')) buf[--n] = 0;
    for (size_t i = 1; i < n; i++) {
        if (buf[i] == '\\' || buf[i] == '/') {
            /* Do not try to create a drive root such as C:\ */
            if (i == 2 && buf[1] == ':') continue;
            char save = buf[i];
            buf[i] = 0;
            if (buf[0] && !rx_mkdir_one(buf)) return 0;
            buf[i] = save;
        }
    }
    return rx_mkdir_one(buf);
}
static int rx_remove_file(const char *path) {
#ifdef _WIN32
    wchar_t w[RX_PATH];
    rx_widen(path, w, RX_PATH);
    return DeleteFileW(w) || !rx_file_exists(path);
#else
    char p[RX_PATH];
    rx_copy(p, sizeof p, path);
    rx_native(p);
    return remove(p) == 0 || !rx_file_exists(path);
#endif
}
static int rx_rename_path(const char *from, const char *to) {
#ifdef _WIN32
    wchar_t wf[RX_PATH], wt[RX_PATH];
    rx_widen(from, wf, RX_PATH);
    rx_widen(to, wt, RX_PATH);
    return MoveFileExW(wf, wt, MOVEFILE_COPY_ALLOWED) != 0;
#else
    char f[RX_PATH], t[RX_PATH];
    rx_copy(f, sizeof f, from); rx_native(f);
    rx_copy(t, sizeof t, to); rx_native(t);
    return rename(f, t) == 0;
#endif
}
static const char *rx_basename(const char *path) {
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '\\' || *p == '/') b = p + 1;
    return b;
}
static int rx_ieq(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == *b;
}
static int rx_has_ext(const char *name, const char *const *exts) {
    const char *dot = strrchr(name, '.');
    if (!dot) return 0;
    for (int i = 0; exts[i]; i++) if (rx_ieq(dot, exts[i])) return 1;
    return 0;
}
static int rx_is_floppy_ext(const char *name) {
    /* Formats neetan can load as floppies. .img/.dup are retained from the
       first launcher for raw images the user explicitly supplies. */
    static const char *exts[] = {".dim", ".xdf", ".hdm", ".d88", ".d98",
                                 ".88d", ".98d", ".nfd", ".fdi", ".2hd",
                                 ".img", ".ima", ".dup", NULL};
    return rx_has_ext(name, exts);
}
static int rx_is_hdd_ext(const char *name) {
    /* machine_x68k::insert_hdd rejects every non-.hdf HDD image. */
    static const char *exts[] = {".hdf", NULL};
    return rx_has_ext(name, exts);
}
static int rx_is_unsupported_hdd_ext(const char *name) {
    /* Recognise other HDD containers only to warn instead of silently
       treating them as floppies. */
    static const char *exts[] = {".hdi", ".nhd", ".thd", ".hdd", ".hds",
                                 ".h0", ".h1", ".h2", ".h3", ".h4", NULL};
    return rx_has_ext(name, exts);
}
static int rx_is_media_ext(const char *name) {
    return rx_is_floppy_ext(name) || rx_is_hdd_ext(name) ||
           rx_is_unsupported_hdd_ext(name);
}
static int rx_cmp_str(const void *a, const void *b) {
    return strcmp((const char *)a, (const char *)b);
}
static int rx_is_zip_ext(const char *name) {
    static const char *exts[] = {".zip", NULL};
    return rx_has_ext(name, exts);
}
/* Natural filename order: Disk2 before Disk10, case-insensitive. */
static int rx_natural_cmp(const char *a, const char *b) {
    const unsigned char *x = (const unsigned char *)a;
    const unsigned char *y = (const unsigned char *)b;
    while (*x && *y) {
        if (isdigit(*x) && isdigit(*y)) {
            const unsigned char *xs = x, *ys = y;
            while (*x == '0') x++;
            while (*y == '0') y++;
            const unsigned char *xe = x, *ye = y;
            while (isdigit(*xe)) xe++;
            while (isdigit(*ye)) ye++;
            size_t xl = (size_t)(xe - x), yl = (size_t)(ye - y);
            if (xl != yl) return xl < yl ? -1 : 1;
            int c = xl ? memcmp(x, y, xl) : 0;
            if (c) return c < 0 ? -1 : 1;
            /* Equal value: fewer leading zeroes first, then continue. */
            size_t xz = (size_t)(x - xs), yz = (size_t)(y - ys);
            if (xz != yz) return xz < yz ? -1 : 1;
            x = xe; y = ye;
            continue;
        }
        int cx = tolower(*x), cy = tolower(*y);
        if (cx != cy) return cx < cy ? -1 : 1;
        x++; y++;
    }
    if (*x == *y) return strcmp(a, b);
    return *x ? 1 : -1;
}
static int rx_cmp_natural_str(const void *a, const void *b) {
    return rx_natural_cmp((const char *)a, (const char *)b);
}

/* ---------- INI (key=value, UTF-8, ; and # comments, sections ignored) ---------- */
static int rx_ini_get(const char *path, const char *key, char *out, size_t cap) {
    FILE *f = rx_fopen(path, "rb");
    if (!f) return 0;
    char line[1024];
    int found = 0;
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t' || (unsigned char)*s == 0xEF ||
               (unsigned char)*s == 0xBB || (unsigned char)*s == 0xBF) s++;
        if (*s == ';' || *s == '#' || *s == '[' || !*s) continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = s, *v = eq + 1;
        while (*k && isspace((unsigned char)k[strlen(k) - 1])) k[strlen(k) - 1] = 0;
        while (*v == ' ' || *v == '\t') v++;
        size_t lv = strlen(v);
        while (lv && (v[lv - 1] == '\n' || v[lv - 1] == '\r' ||
                      v[lv - 1] == ' ' || v[lv - 1] == '\t')) v[--lv] = 0;
        if (rx_ieq(k, key)) { rx_copy(out, cap, v); found = 1; break; }
    }
    fclose(f);
    return found;
}
/* Set/remove one key in an ini, preserving every other line verbatim
   (Info\<CODE>.ini is user data: F2 mount definitions write only the
   keys they own). value NULL/"" removes the key. Duplicate keys are
   collapsed to the first. Written via a temp file + replace so a
   crash mid-write cannot truncate the user's ini. */
static int rx_ini_set(const char *path, const char *key,
                      const char *value) {
    char tmp[RX_PATH];
    snprintf(tmp, sizeof tmp, "%s.tmp-retrox68k", path);
    FILE *in = rx_fopen(path, "rb");
    FILE *out = rx_fopen(tmp, "wb");
    if (!out) { if (in) fclose(in); return 0; }
    int written = 0, ok = 1;
    char line[2048];
    if (in) {
        while (fgets(line, sizeof line, in)) {
            char probe[2048];
            rx_copy(probe, sizeof probe, line);
            char *s = probe;
            while (*s == ' ' || *s == '\t' ||
                   (unsigned char)*s == 0xEF ||
                   (unsigned char)*s == 0xBB ||
                   (unsigned char)*s == 0xBF) s++;
            int is_key = 0;
            if (*s && *s != ';' && *s != '#' && *s != '[') {
                char *eq = strchr(s, '=');
                if (eq) {
                    *eq = 0;
                    while (*s && isspace((unsigned char)s[strlen(s) - 1]))
                        s[strlen(s) - 1] = 0;
                    is_key = rx_ieq(s, key);
                }
            }
            if (is_key) {
                if (!written && value && value[0]) {
                    if (fprintf(out, "%s=%s\n", key, value) < 0) ok = 0;
                    written = 1;
                }
                continue; /* replaced once, duplicates dropped */
            }
            if (fputs(line, out) == EOF) ok = 0;
        }
        fclose(in);
    }
    if (ok && !written && value && value[0])
        if (fprintf(out, "%s=%s\n", key, value) < 0) ok = 0;
    if (fclose(out) != 0) ok = 0;
    if (!ok) { rx_remove_file(tmp); return 0; }
    rx_remove_file(path);
    if (!rx_rename_path(tmp, path)) { rx_remove_file(tmp); return 0; }
    return 1;
}
static int rx_parse_bool(const char *v) {
    if (!v || !*v) return -1;
    if (!strcmp(v, "1") || rx_ieq(v, "on") || rx_ieq(v, "true") ||
        rx_ieq(v, "yes")) return 1;
    if (!strcmp(v, "0") || rx_ieq(v, "off") || rx_ieq(v, "false") ||
        rx_ieq(v, "no")) return 0;
    return -1;
}
static int rx_parse_percent(const char *v, int fallback) {
    if (!v || !*v) return fallback;
    char *end = NULL;
    long n = strtol(v, &end, 10);
    if (end == v) return fallback;
    if (n < 0) n = 0;
    if (n > 100) n = 100;
    return (int)n;
}
/* The engine's complete display-filter list. The launcher used to expose
   only the CRT parameter rows, so the other modes looked lost even though
   neetan already had them: Original is nearest-neighbour with CRT off,
   Bilinear and Pixelart are the engine scaling modes with CRT off, and CRT
   enables the parameterized CRT shader. Unknown values fall back to CRT,
   preserving the previous default instead of passing an invalid CLI value. */
static const char *rx_filter_canonical(const char *v) {
    if (rx_ieq(v, "original") || rx_ieq(v, "nearest") || rx_ieq(v, "none"))
        return "original";
    if (rx_ieq(v, "bilinear") || rx_ieq(v, "linear"))
        return "bilinear";
    if (rx_ieq(v, "pixelart") || rx_ieq(v, "sharp"))
        return "pixelart";
    return "crt";
}
/* Unified load acceleration (one F2 dropdown, no duplicate switches):
   boot = DEFAULT ON for all games (IPL/Human68k/driver/disk waits
   fast-forward, stopping at title/music-select/input; never skips a
   choice) / off = F2 opt-out / auto = black-screen warp any time /
   manual = hold Tab to fast-forward. Warp mutes audio+MIDI. */
static const char *rx_load_accel_canonical(const char *v) {
    if (rx_ieq(v, "auto")) return "auto";
    if (rx_ieq(v, "boot") || rx_ieq(v, "on")) return "boot";
    if (rx_ieq(v, "manual") || rx_ieq(v, "tab")) return "manual";
    return "off";
}
/* Two recommended tiers (Chang 2026-12-17: X68000 only has two
   meaningful groups; the balanced middle tier copied from Flight
   was removed -- its boot accel was identical to high, only the
   CRT strength differed, and that is a micro-adjustment below).
   One pick sets the whole display + load-accel group. Game logic /
   guest speed never change; only post-processing and how hard
   boot/loading warp may run.
     0 high       CRT full (60/30/mask/glow/vignette) + boot warp
                  (real FDC/MIDI timing: the retreat if direct
                  mapping ever overflows the SC-8850)
     1 efficiency original filter (CRT off, nearest) + auto warp
                  (engine warps black/loading screens any time with
                  a larger step budget and direct-maps disk/MIDI
                  waits away: fastest boot on slow PCs)
   Micro-adjusting any row below makes the tier custom (2).
   Old three-tier ini files: the label is re-derived from the rows
   on load, so a saved balanced group keeps its exact rows and
   simply reads custom; nothing is rewritten. */
static void rx_tier_apply(RxSettings *s, int tier) {
    if (tier == 0) {
        rx_copy(s->filter, sizeof s->filter, "crt");
        s->crt_scan = 60; s->crt_curve = 30;
        s->crt_mask = s->crt_glow = s->crt_vignette = 1;
        rx_copy(s->load_accel, sizeof s->load_accel, "boot");
    } else {
        rx_copy(s->filter, sizeof s->filter, "original");
        /* CRT params stay ready for a later tier switch. */
        rx_copy(s->load_accel, sizeof s->load_accel, "auto");
        tier = 1;
    }
    s->perf_tier = tier;
    s->boot_warp = 1;
}
/* Which tier the current rows exactly match, or 2 (custom). The
   efficiency tier ignores CRT params (CRT is off there). */
static int rx_tier_match(const RxSettings *s) {
    if (rx_ieq(s->filter, "original") && rx_ieq(s->load_accel, "auto"))
        return 1;
    if (rx_ieq(s->filter, "crt") && rx_ieq(s->load_accel, "boot") &&
        s->crt_scan == 60 && s->crt_curve == 30 && s->crt_mask &&
        s->crt_glow && s->crt_vignette)
        return 0;
    return 2;
}
static const char *rx_language_canonical(const char *v) {
    if (rx_ieq(v, "en") || rx_ieq(v, "english")) return "en";
    if (rx_ieq(v, "ja") || rx_ieq(v, "japanese")) return "ja";
    return "zh-TW";
}
/* F3 cycle: zh-TW -> en -> ja -> zh-TW (menu layer only; in-game keys,
   F11=XF1 included, belong to the engine and are untouched). */
static const char *rx_language_next(const char *v) {
    if (rx_ieq(v, "en")) return "ja";
    if (rx_ieq(v, "ja")) return "zh-TW";
    return "en";
}
/* Predicted Human68k drive letters for FD1/FD2/HDD1/HDD2/CD.
   The boot device is always A:. Floppy boot: FD A:/B:, HDD C:/D:.
   HDD boot: HDD1 A:, FD B:/C:, HDD2 D: (Neo Kobe X68000 notes:
   "if you boot from the hard disk, the hard disk becomes A:, while
   the floppy drives become B: and C:"). These are predictions only:
   HDD partition counts and drivers (SxSI, CD) loaded later can push
   letters further, and the CD letter is driver-decided ('?'). */
static void rx_predict_letters(int hdd_boot, char letters[5]) {
    if (hdd_boot) {
        letters[0] = 'B'; letters[1] = 'C';
        letters[2] = 'A'; letters[3] = 'D';
    } else {
        letters[0] = 'A'; letters[1] = 'B';
        letters[2] = 'C'; letters[3] = 'D';
    }
    letters[4] = '?'; /* CD: driver decides */
}
/* Parse one engine IPC status reply (tab-separated, paths may hold
   spaces but never tabs):
   ok<TAB>boot<TAB>fd1<TAB>fd1<TAB><path|-><TAB>fd2<TAB><path|->
     <TAB>hdd1<TAB><path|-><TAB>hdd2<TAB><path|-><TAB>cd<TAB><path|->
     [<TAB>show<TAB>n][<TAB>paused<TAB>0|1]
     [<TAB>fd1idx<TAB>i<TAB>fd1total<TAB>n<TAB>fd1next<TAB><path|->
      <TAB>fd2idx<TAB>i<TAB>fd2total<TAB>n<TAB>fd2next<TAB><path|->
      <TAB>swap<TAB>n<TAB>swapdrive<TAB>0|1<TAB>swapreason<TAB>text
      <TAB>autopaused<TAB>0|1]
   The appended pairs are parsed by key, so older engines (without
   them) and future appends both work. idx -1 = empty slot; idx -2
   here means the engine did not report it. A swap count change is
   the auto-pop-up signal; swapdrive 0/1 is the row to highlight. */
typedef struct {
    char boot[16];
    char paths[5][RX_PATH]; /* FD1/FD2/HDD1/HDD2/CD (cd legacy, unused) */
    long show;
    int paused;
    int fd_idx[2];          /* -1 empty, -2 not reported */
    int fd_total[2];
    char fd_next[2][RX_PATH]; /* path or "-" */
    long swap;              /* -1 not reported */
    int swap_drive;         /* 0=FD1 1=FD2, -1 none/not reported */
    char swap_reason[256];
    int auto_paused;
} RxIpcStatus;
static int rx_parse_ipc_status_ex(char *line, RxIpcStatus *st) {
    static const char *const keys[5] = {"fd1", "fd2", "hdd1", "hdd2", "cd"};
    char *fields[64];
    int n = 0;
    char *p = line;
    while (n < 64) {
        fields[n++] = p;
        char *tab = strchr(p, '\t');
        if (!tab) break;
        *tab = 0;
        p = tab + 1;
    }
    if (n < 13 || strcmp(fields[0], "ok") || strcmp(fields[1], "boot"))
        return 0;
    for (int i = 0; i < 5; i++)
        if (strcmp(fields[3 + i * 2], keys[i])) return 0;
    memset(st, 0, sizeof *st);
    rx_copy(st->boot, sizeof st->boot, fields[2]);
    for (int i = 0; i < 5; i++)
        rx_copy(st->paths[i], RX_PATH, fields[4 + i * 2]);
    st->fd_idx[0] = st->fd_idx[1] = -2;
    rx_copy(st->fd_next[0], RX_PATH, "-");
    rx_copy(st->fd_next[1], RX_PATH, "-");
    st->swap = -1;
    st->swap_drive = -1;
    for (int i = 13; i + 1 < n; i += 2) {
        const char *k = fields[i], *v = fields[i + 1];
        if (!strcmp(k, "show")) st->show = strtol(v, NULL, 10);
        else if (!strcmp(k, "paused")) st->paused = atoi(v);
        else if (!strcmp(k, "fd1idx")) st->fd_idx[0] = atoi(v);
        else if (!strcmp(k, "fd1total")) st->fd_total[0] = atoi(v);
        else if (!strcmp(k, "fd1next")) rx_copy(st->fd_next[0], RX_PATH, v);
        else if (!strcmp(k, "fd2idx")) st->fd_idx[1] = atoi(v);
        else if (!strcmp(k, "fd2total")) st->fd_total[1] = atoi(v);
        else if (!strcmp(k, "fd2next")) rx_copy(st->fd_next[1], RX_PATH, v);
        else if (!strcmp(k, "swap")) st->swap = strtol(v, NULL, 10);
        else if (!strcmp(k, "swapdrive")) st->swap_drive = atoi(v);
        else if (!strcmp(k, "swapreason"))
            rx_copy(st->swap_reason, sizeof st->swap_reason, v);
        else if (!strcmp(k, "autopaused")) st->auto_paused = atoi(v);
        /* unknown appended keys are ignored, never fatal */
    }
    return 1;
}
static int rx_parse_ipc_status(char *line, char *boot, size_t boot_cap,
                               char paths[5][RX_PATH], long *show_out,
                               int *paused_out) {
    RxIpcStatus st;
    if (!rx_parse_ipc_status_ex(line, &st)) return 0;
    rx_copy(boot, boot_cap, st.boot);
    for (int i = 0; i < 5; i++) rx_copy(paths[i], RX_PATH, st.paths[i]);
    if (show_out) *show_out = st.show;
    if (paused_out) *paused_out = st.paused;
    return 1;
}
static void rx_settings_default(RxSettings *s) {
    rx_copy(s->midi_device, sizeof s->midi_device, "USB MIDI");
    rx_copy(s->midi_in_device, sizeof s->midi_in_device, "None");
    rx_copy(s->midi_mode, sizeof s->midi_mode, "external");
    rx_copy(s->machine, sizeof s->machine, "x68000");
    /* Default tier is efficiency (low-speed PCs, fastest boot):
       original filter + auto warp. CRT params keep the high-tier
       values ready for a one-pick switch in F2. */
    s->boot_warp = 1;
    rx_copy(s->load_accel, sizeof s->load_accel, "auto");
    rx_copy(s->language, sizeof s->language, "zh-TW");
    rx_copy(s->filter, sizeof s->filter, "original");
    s->crt_scan = 60;
    s->crt_curve = 30;
    s->crt_mask = 1;
    s->crt_glow = 1;
    s->crt_vignette = 1;
    s->perf_tier = 1;
    s->mount_window = 0; /* UI launch: F2 opt-in; direct launch: on */
    s->last_game[0] = 0;
    s->last_scroll = 0;
}
static void rx_settings_load(const char *root, RxSettings *s) {
    char path[RX_PATH], v[256];
    rx_settings_default(s);
    rx_join(path, sizeof path, root, "RetroX68K.ini");
    if (rx_ini_get(path, "MidiDevice", v, sizeof v) && v[0])
        rx_copy(s->midi_device, sizeof s->midi_device, v);
    if (rx_ini_get(path, "MidiInDevice", v, sizeof v) && v[0])
        rx_copy(s->midi_in_device, sizeof s->midi_in_device, v);
    if (rx_ini_get(path, "MidiMode", v, sizeof v) && v[0])
        rx_copy(s->midi_mode, sizeof s->midi_mode, v);
    rx_copy(s->machine, sizeof s->machine, "x68000");
    /* Ini compatibility: an explicit BootWarp=/LoadAccel= (including
       off, written by an older F2 save) is respected as the user's
       choice; when neither key exists (new install / no setting) the
       default above stands: boot acceleration on. LoadAccel= is read
       after BootWarp= and wins when both are present. */
    if (rx_ini_get(path, "BootWarp", v, sizeof v)) {
        int b = rx_parse_bool(v);
        if (b >= 0) {
            s->boot_warp = b;
            rx_copy(s->load_accel, sizeof s->load_accel,
                    b ? "boot" : "off");
        }
    }
    if (rx_ini_get(path, "LoadAccel", v, sizeof v) && v[0]) {
        rx_copy(s->load_accel, sizeof s->load_accel,
                rx_load_accel_canonical(v));
        s->boot_warp = rx_ieq(s->load_accel, "auto") ||
                       rx_ieq(s->load_accel, "boot");
    }
    if (rx_ini_get(path, "Language", v, sizeof v) && v[0])
        rx_copy(s->language, sizeof s->language,
                rx_language_canonical(v));
    if (rx_ini_get(path, "Filter", v, sizeof v) && v[0])
        rx_copy(s->filter, sizeof s->filter, rx_filter_canonical(v));
    if (rx_ini_get(path, "CrtScan", v, sizeof v))
        s->crt_scan = rx_parse_percent(v, s->crt_scan);
    if (rx_ini_get(path, "CrtCurve", v, sizeof v))
        s->crt_curve = rx_parse_percent(v, s->crt_curve);
    if (rx_ini_get(path, "CrtMask", v, sizeof v)) {
        int b = rx_parse_bool(v);
        if (b >= 0) s->crt_mask = b;
    }
    if (rx_ini_get(path, "CrtGlow", v, sizeof v)) {
        int b = rx_parse_bool(v);
        if (b >= 0) s->crt_glow = b;
    }
    if (rx_ini_get(path, "CrtVignette", v, sizeof v)) {
        int b = rx_parse_bool(v);
        if (b >= 0) s->crt_vignette = b;
    }
    if (rx_ini_get(path, "MountWindow", v, sizeof v)) {
        int b = rx_parse_bool(v);
        if (b >= 0) s->mount_window = b;
    }
    if (rx_ini_get(path, "LastGame", v, sizeof v) && v[0])
        rx_copy(s->last_game, sizeof s->last_game, v);
    if (rx_ini_get(path, "LastScroll", v, sizeof v) && v[0]) {
        int n = atoi(v);
        s->last_scroll = n > 0 ? n : 0;
    }
    /* Tier label is derived from the rows themselves (an old ini
       with explicit Filter=/LoadAccel= is never rewritten here).
       This also migrates three-tier ini files: old efficiency rows
       read as tier 1, old balanced rows keep their settings and
       read as custom (2), old custom stays custom. */
    (void)rx_ini_get(path, "PerfTier", v, sizeof v);
    s->perf_tier = rx_tier_match(s);
}
static int rx_settings_save(const char *root, const RxSettings *s) {
    char path[RX_PATH];
    rx_join(path, sizeof path, root, "RetroX68K.ini");
    FILE *f = rx_fopen(path, "wb");
    if (!f) return 0;
    fprintf(f,
        "; RetroX68K F2 settings (user data - update packages must not overwrite)\n"
        "[RetroX68K]\n"
        "MidiMode=%s\n"
        "MidiDevice=%s\n"
        "MidiInDevice=%s\n"
        "Machine=%s\n"
        "LoadAccel=%s\n"
        "BootWarp=%s\n"
        "Language=%s\n"
        "Filter=%s\n"
        "CrtScan=%d\n"
        "CrtCurve=%d\n"
        "CrtMask=%s\n"
        "CrtGlow=%s\n"
        "CrtVignette=%s\n"
        "PerfTier=%d\n"
        "MountWindow=%s\n"
        "LastGame=%s\n"
        "LastScroll=%d\n",
        s->midi_mode, s->midi_device,
        s->midi_in_device[0] ? s->midi_in_device : "None",
        "x68000",
        rx_load_accel_canonical(s->load_accel),
        (rx_ieq(s->load_accel, "auto") || rx_ieq(s->load_accel, "boot"))
            ? "on" : "off",
        rx_language_canonical(s->language),
        rx_filter_canonical(s->filter),
        s->crt_scan, s->crt_curve, s->crt_mask ? "on" : "off",
        s->crt_glow ? "on" : "off", s->crt_vignette ? "on" : "off",
        s->perf_tier,
        s->mount_window ? "on" : "off",
        s->last_game, s->last_scroll > 0 ? s->last_scroll : 0);
    fclose(f);
    return 1;
}

/* ---------- directory enumeration ---------- */
typedef int (*RxDirCb)(const char *name, int is_dir, void *ctx);
#ifdef _WIN32
static void rx_utf8(const wchar_t *w, char *out, size_t cap) {
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
}
static int rx_list_dir(const char *dir_utf8, RxDirCb cb, void *ctx) {
    wchar_t wdir[RX_PATH], pattern[RX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, dir_utf8, -1, wdir, RX_PATH);
    _snwprintf(pattern, RX_PATH, L"%s\\*", wdir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        char name[512];
        rx_utf8(fd.cFileName, name, sizeof name);
        n += cb(name, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, ctx);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}
#else
static int rx_list_dir(const char *dir, RxDirCb cb, void *ctx) {
    char d[RX_PATH];
    rx_copy(d, sizeof d, dir);
    rx_native(d);
    DIR *dp = opendir(d);
    if (!dp) return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(dp))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char full[RX_PATH];
        snprintf(full, sizeof full, "%s/%s", d, e->d_name);
        struct stat st;
        int is_dir = (stat(full, &st) == 0 && S_ISDIR(st.st_mode));
        n += cb(e->d_name, is_dir, ctx);
    }
    closedir(dp);
    return n;
}
#endif

/* Recursive delete, used only for our own cache temp/replaced dirs.
   Callers must pass a path they constructed under saves\<CODE>\media\. */
struct RxRemoveCtx { char dir[RX_PATH]; int ok; };
static int rx_remove_tree(const char *path);
static int rx_remove_cb(const char *name, int is_dir, void *ctx) {
    struct RxRemoveCtx *c = (struct RxRemoveCtx *)ctx;
    char child[RX_PATH];
    rx_join(child, sizeof child, c->dir, name);
    if (is_dir) { if (!rx_remove_tree(child)) c->ok = 0; }
    else if (!rx_remove_file(child)) c->ok = 0;
    return 1;
}
static int rx_remove_tree(const char *path) {
    if (!rx_dir_exists(path)) return !rx_file_exists(path);
    struct RxRemoveCtx c;
    rx_copy(c.dir, sizeof c.dir, path);
    c.ok = 1;
    rx_list_dir(path, rx_remove_cb, &c);
#ifdef _WIN32
    wchar_t w[RX_PATH];
    rx_widen(path, w, RX_PATH);
    if (!RemoveDirectoryW(w)) c.ok = 0;
#else
    char pth[RX_PATH];
    rx_copy(pth, sizeof pth, path);
    rx_native(pth);
    if (rmdir(pth) != 0) c.ok = 0;
#endif
    return c.ok && !rx_dir_exists(path);
}
static int rx_count_cb(const char *name, int is_dir, void *ctx) {
    (void)name; (void)is_dir; (void)ctx;
    return 1;
}
static int rx_dir_is_empty(const char *path) {
    if (!rx_dir_exists(path)) return 1;
    return rx_list_dir(path, rx_count_cb, NULL) == 0;
}

struct RxNames { char (*items)[256]; int n, cap; int dirs_only; int disks_only; };
static int rx_collect(const char *name, int is_dir, void *ctx) {
    struct RxNames *c = (struct RxNames *)ctx;
    if (c->dirs_only && !is_dir) return 0;
    if (c->disks_only && (is_dir || (!rx_is_media_ext(name) && !rx_is_zip_ext(name)))) return 0;
    if (c->n >= c->cap) return 0;
    rx_copy(c->items[c->n++], 256, name);
    return 1;
}

static void rx_resolve_media_path(const RxGame *g, const char *name,
                                  char *out, size_t cap) {
    while (*name == ' ' || *name == '\t') name++;
    if (strchr(name, '\\') || strchr(name, '/') || name[1] == ':')
        rx_copy(out, cap, name);
    else
        rx_join(out, cap, g->dir, name);
}
static int rx_path_list_contains(char (*items)[RX_PATH], int n,
                                 const char *path) {
    for (int i = 0; i < n; i++) if (rx_ieq(items[i], path)) return 1;
    return 0;
}
static int rx_hdd_list_contains(const RxGame *g, const char *path) {
    for (int i = 0; i < RX_MAX_HDDS; i++)
        if (g->hdd_present[i] && rx_ieq(g->hdds[i], path)) return 1;
    return 0;
}
static void rx_add_media_path(RxGame *g, const char *path) {
    if (rx_is_hdd_ext(path)) {
        if (!rx_hdd_list_contains(g, path)) {
            for (int i = 0; i < RX_MAX_HDDS; i++) {
                if (!g->hdd_present[i] && !g->hdd_slot_locked[i]) {
                    rx_copy(g->hdds[i], RX_PATH, path);
                    g->hdd_present[i] = 1;
                    g->nhdd++;
                    break;
                }
            }
        }
    } else if (rx_has_ext(path, (const char *[]){".cue", ".ccd", ".iso", NULL})) {
        /* Not X68000 media for this launcher: ignored. */
    } else if (rx_is_floppy_ext(path)) {
        if (g->ndisk < RX_MAX_DISKS &&
            !rx_path_list_contains(g->disks, g->ndisk, path))
            rx_copy(g->disks[g->ndisk++], RX_PATH, path);
    } else if (rx_is_unsupported_hdd_ext(path)) {
        if (g->nunsupported < RX_MAX_UNSUPPORTED &&
            !rx_path_list_contains(g->unsupported, g->nunsupported, path))
            rx_copy(g->unsupported[g->nunsupported++], RX_PATH, path);
    }
}
static void rx_add_explicit_hdd(RxGame *g, const char *name, int slot) {
    char path[RX_PATH];
    rx_resolve_media_path(g, name, path, sizeof path);
    /* Explicit slot definition accepts .hdf and .hdi (F2 點選映像):
       .hdi is converted to a cache .hdf at launch (4096-byte Anex86
       header stripped, guest writes synced back on exit). Folder
       auto-scan stays .hdf-only so a stray PC-98 .hdi is never
       silently mounted. */
    if (!rx_is_hdd_ext(path) &&
        !rx_has_ext(path, (const char *[]){".hdi", NULL})) {
        rx_add_media_path(g, path); /* records it as unsupported */
        return;
    }
    if (slot < 0 || slot >= RX_MAX_HDDS) return;
    rx_copy(g->hdd_explicit[slot], RX_PATH, path);
    g->hdd_slot_locked[slot] = 1;
    /* A stale explicit Hdd= name (user renamed the .hdf) must not occupy
       HDD1 with a nonexistent path: the engine then fails to insert it
       and the real image found by the folder scan is demoted to HDD2,
       so the game "cannot open" (Bubble Bobble / SF2CE report). Skip
       missing explicit names and let the scan fill the slot. */
    if (!rx_file_exists(path)) return;
    if (!g->hdd_present[slot]) g->nhdd++;
    rx_copy(g->hdds[slot], RX_PATH, path);
    g->hdd_present[slot] = 1;
}

/* Any .hdf filename in the game folder is accepted; Info Hdd= is only
   a preference, never a requirement (SF2CE report: the fixed template
   name STREET_FIGHTER_2_CHAMPION_EDITION.HDF produced a missing-media
   dialog even though the user's HDF was right there under another
   name). Also look one subfolder deep, in case the image was unpacked
   into GAME\<CODE>\<something>\. */
static void rx_scan_hdds_in(RxGame *g, const char *dir) {
    static char names[64][256];
    struct RxNames d = {names, 0, 64, 0, 1};
    rx_list_dir(dir, rx_collect, &d);
    qsort(names, d.n, 256, rx_cmp_str);
    for (int j = 0; j < d.n; j++) {
        char path[RX_PATH];
        rx_join(path, sizeof path, dir, names[j]);
        if (rx_is_hdd_ext(path)) rx_add_media_path(g, path);
    }
}
static void rx_scan_hdds(RxGame *g) {
    rx_scan_hdds_in(g, g->dir);
    static char subs[32][256];
    struct RxNames d = {subs, 0, 32, 1, 0};
    rx_list_dir(g->dir, rx_collect, &d);
    qsort(subs, d.n, 256, rx_cmp_str);
    for (int j = 0; j < d.n; j++) {
        char sub[RX_PATH];
        rx_join(sub, sizeof sub, g->dir, subs[j]);
        rx_scan_hdds_in(g, sub);
    }
}
/* Launch-time refresh: if the recorded HDD is gone (renamed/moved after
   the menu scan) or none was found, rescan the folder right now and
   mount whatever .hdf is actually there instead of failing. */
static void rx_refresh_hdds(RxGame *g) {
    if (g->hdd_scan_disabled) return;
    /* Defined slots (explicit HDF/HDI image or none) are locked:
       a folder rescan must never move a game .hdf into them.
       Only auto-scan slots refresh. */
    int stale = 0;
    for (int j = 0; j < RX_MAX_HDDS; j++) {
        if (g->hdd_slot_locked[j]) continue;
        if (!g->hdd_present[j] || !rx_file_exists(g->hdds[j])) stale = 1;
    }
    if (!stale) return;
    for (int j = 0; j < RX_MAX_HDDS; j++) {
        if (g->hdd_slot_locked[j]) continue;
        if (g->hdd_present[j]) g->nhdd--;
        g->hdds[j][0] = 0;
        g->hdd_present[j] = 0;
    }
    rx_scan_hdds(g);
}

/* ---------- scan GAME\\<CODE>\\ + Info\<CODE>.ini/.jpg ---------- */
static const char *rx_canonical_code(const char *code) {
    if (rx_ieq(code, "AFTERBURNER2_X68K")) return "ABURNER2_X68K";
    if (rx_ieq(code, "BUBBLEBOBBLE_X68K")) return "BUBBLE_BOBBLE_X68K";
    if (rx_ieq(code, "GAROU_X68K")) return "GAROU_SP_X68K";
    if (rx_ieq(code, "SF2_X68K") || rx_ieq(code, "STREETFIGHTER2_X68K") ||
        rx_ieq(code, "STREET_FIGHTER_2_X68K"))
        return "SF2CE_X68K";
    return code;
}
static const char *rx_effective_machine(const RxGame *g,
                                        const RxSettings *s);
static const char *rx_effective_midi_mode(const RxGame *g,
                                          const RxSettings *s);
static int rx_bios_report(const char *root, const char *machine,
                          char *out, size_t cap);
static int rx_mt32_report(const char *root, char *out, size_t cap);
/* saves\<CODE>\ holds anything besides the HDI working copies
   counts as save data. */
struct RxSaveCtx { int found; };
static int rx_save_cb(const char *name, int is_dir, void *ctx) {
    (void)is_dir;
    struct RxSaveCtx *c = (struct RxSaveCtx *)ctx;
    if (
        !rx_ieq(name, "hdd1-from-hdi.hdf") &&
        !rx_ieq(name, "hdd2-from-hdi.hdf") &&
        !rx_ieq(name, "hdd1-from-hdi.txt") &&
        !rx_ieq(name, "hdd2-from-hdi.txt"))
        c->found = 1;
    return 1;
}
static int rx_has_save(const char *root, const RxGame *g) {
    char tmp[RX_PATH], dir[RX_PATH];
    rx_join(tmp, sizeof tmp, root, "saves");
    rx_join(dir, sizeof dir, tmp, g->code);
    struct RxSaveCtx c = {0};
    rx_list_dir(dir, rx_save_cb, &c);
    return c.found;
}
/* Status, computed once per scan: no existing media, media but a
   launch gate would refuse (listed file gone / engine / BIOS /
   MT-32 ROMs), or playable. */
static void rx_game_status(const char *root, RxGame *g,
                           const RxSettings *settings) {
    int present = 0, missing_file = 0;
    for (int j = 0; j < g->ndisk; j++)
        if (rx_file_exists(g->disks[j])) present = 1; else missing_file = 1;
    for (int j = 0; j < RX_MAX_HDDS; j++) {
        if (!g->hdd_present[j]) continue;
        if (rx_file_exists(g->hdds[j])) present = 1; else missing_file = 1;
    }
    g->has_save = rx_has_save(root, g);
    if (!present) {
        g->status = RX_ST_NO_MEDIA;
        g->status_reason = RX_SR_MEDIA;
        return;
    }
    char tmp[RX_PATH], engine[RX_PATH], report[512];
    rx_join(tmp, sizeof tmp, root, "engines");
    rx_join(engine, sizeof engine, tmp, "neetan.exe");
    if (missing_file) {
        g->status = RX_ST_NOT_READY; g->status_reason = RX_SR_FILE;
    } else if (!rx_file_exists(engine)) {
        g->status = RX_ST_NOT_READY; g->status_reason = RX_SR_ENGINE;
    } else if (rx_bios_report(root, rx_effective_machine(g, settings),
                              report, sizeof report)) {
        g->status = RX_ST_NOT_READY; g->status_reason = RX_SR_BIOS;
    } else if (rx_ieq(rx_effective_midi_mode(g, settings), "mt32") &&
               rx_mt32_report(root, report, sizeof report)) {
        g->status = RX_ST_NOT_READY; g->status_reason = RX_SR_MT32;
    } else {
        g->status = RX_ST_PLAYABLE; g->status_reason = RX_SR_NONE;
    }
}
/* Year/company for the player-language second line: Info Year= /
   Company= (Publisher= alias) wins; known titles have built-ins
   because Info is user data update packages must not overwrite, so an
   old Info without the new keys still shows the line. */
static void rx_year_company_builtin(RxGame *g) {
    const char *code = rx_canonical_code(g->code);
    const char *year = "", *company = "";
    if (rx_ieq(code, "DRACULA_X68K")) { year = "1988"; company = "Konami"; }
    else if (rx_ieq(code, "ABURNER2_X68K")) { year = "1989"; company = "電波新聞社"; }
    else if (rx_ieq(code, "BUBBLE_BOBBLE_X68K")) { year = "1990"; company = "電波新聞社"; }
    else if (rx_ieq(code, "SF2CE_X68K")) { year = "1993"; company = "Capcom"; }
    else if (rx_ieq(code, "GAROU_SP_X68K")) { year = "1994"; company = "魔法株式會社"; }
    if (!g->year[0]) rx_copy(g->year, sizeof g->year, year);
    if (!g->company[0]) rx_copy(g->company, sizeof g->company, company);
}
static int rx_scan_games(const char *root, const RxSettings *settings,
                         RxGame *games, int cap) {
    rx_copy(g_root_known, sizeof g_root_known, root);
    char game_root[RX_PATH];
    rx_join(game_root, sizeof game_root, root, "GAME");
    static char codes[RX_MAX_GAMES][256];
    struct RxNames c = {codes, 0, RX_MAX_GAMES, 1, 0};
    rx_list_dir(game_root, rx_collect, &c);
    qsort(codes, c.n, 256, rx_cmp_str);
    int ng = 0;
    for (int i = 0; i < c.n && ng < cap; i++) {
        RxGame *g = &games[ng];
        memset(g, 0, sizeof *g);
        g->boot_warp = -1;
        g->mouse_capture = -1;
        g->crt_scan = g->crt_curve = g->crt_mask = g->crt_glow =
            g->crt_vignette = -1;
        rx_copy(g->code, sizeof g->code, codes[i]);
        rx_copy(g->title, sizeof g->title, codes[i]);
        rx_join(g->dir, sizeof g->dir, game_root, codes[i]);
        /* Info\<CODE>.ini overrides */
        char info[RX_PATH], ini[RX_PATH], v[1024];
        rx_join(info, sizeof info, root, "Info");
        char leaf[320];
        snprintf(leaf, sizeof leaf, "%s.ini", rx_canonical_code(codes[i]));
        rx_join(ini, sizeof ini, info, leaf);
        if (rx_ini_get(ini, "Title", v, sizeof v) && v[0])
            rx_copy(g->title, sizeof g->title, v);
        if (rx_ini_get(ini, "Year", v, sizeof v) && v[0])
            rx_copy(g->year, sizeof g->year, v);
        if (rx_ini_get(ini, "Company", v, sizeof v) && v[0])
            rx_copy(g->company, sizeof g->company, v);
        else if (rx_ini_get(ini, "Publisher", v, sizeof v) && v[0])
            rx_copy(g->company, sizeof g->company, v);
        if (rx_ini_get(ini, "MidiDevice", v, sizeof v))
            rx_copy(g->midi_device, sizeof g->midi_device, v);
        if (rx_ini_get(ini, "MidiMode", v, sizeof v))
            rx_copy(g->midi_mode, sizeof g->midi_mode, v);
        if (rx_ini_get(ini, "Joypad", v, sizeof v))
            rx_copy(g->joypad, sizeof g->joypad, v);
        if (rx_ini_get(ini, "BootWarp", v, sizeof v))
            g->boot_warp = rx_parse_bool(v);
        if (rx_ini_get(ini, "LoadAccel", v, sizeof v) && v[0])
            rx_copy(g->load_accel, sizeof g->load_accel,
                    rx_load_accel_canonical(v));
        if (rx_ini_get(ini, "Description", v, sizeof v))
            rx_copy(g->desc, sizeof g->desc, v);
        if (rx_ini_get(ini, "DescriptionEn", v, sizeof v))
            rx_copy(g->desc_en, sizeof g->desc_en, v);
        if (rx_ini_get(ini, "DescriptionJa", v, sizeof v))
            rx_copy(g->desc_ja, sizeof g->desc_ja, v);
        if (rx_ini_get(ini, "Filter", v, sizeof v) && v[0])
            rx_copy(g->filter, sizeof g->filter, rx_filter_canonical(v));
        /* MouseCapture=on (alias Mouse=on): mouse games capture the
           relative mouse at launch. Info is user data that updates
           never overwrite, so known mouse titles also have a built-in
           default below; Info can still force it off. */
        if (rx_ini_get(ini, "MouseCapture", v, sizeof v))
            g->mouse_capture = rx_parse_bool(v);
        else if (rx_ini_get(ini, "Mouse", v, sizeof v))
            g->mouse_capture = rx_parse_bool(v);
        if (rx_ini_get(ini, "CrtScan", v, sizeof v))
            g->crt_scan = rx_parse_percent(v, -1);
        if (rx_ini_get(ini, "CrtCurve", v, sizeof v))
            g->crt_curve = rx_parse_percent(v, -1);
        if (rx_ini_get(ini, "CrtMask", v, sizeof v))
            g->crt_mask = rx_parse_bool(v);
        if (rx_ini_get(ini, "CrtGlow", v, sizeof v))
            g->crt_glow = rx_parse_bool(v);
        if (rx_ini_get(ini, "CrtVignette", v, sizeof v))
            g->crt_vignette = rx_parse_bool(v);
        snprintf(leaf, sizeof leaf, "%s.jpg", rx_canonical_code(codes[i]));
        rx_join(g->cover, sizeof g->cover, info, leaf);
        g->has_cover = rx_file_exists(g->cover);
        /* Explicit HDD slots first, so a scan cannot move Hdd2= to HDD1.
           Hdd= is an alias for Hdd1=. "none"/"off" disables HDD scanning. */
        int hdd_scan = 1;
        char hv[1024];
        if (rx_ini_get(ini, "Hdd", hv, sizeof hv) && hv[0]) {
            if (rx_ieq(hv, "none") || rx_ieq(hv, "off")) {
                hdd_scan = 0; g->hdd_scan_disabled = 1;
                g->hdd_explicit_none[0] = g->hdd_explicit_none[1] = 1;
                g->hdd_slot_locked[0] = g->hdd_slot_locked[1] = 1;
            } else rx_add_explicit_hdd(g, hv, 0);
        }
        for (int slot = 0; slot < RX_MAX_HDDS; slot++) {
            char key[8];
            snprintf(key, sizeof key, "Hdd%d", slot + 1);
            if (rx_ini_get(ini, key, hv, sizeof hv) && hv[0]) {
                if (rx_ieq(hv, "none") || rx_ieq(hv, "off")) {
                    /* Per-slot none locks only this slot; the other
                       slot still auto-scans / keeps its definition. */
                    g->hdd_explicit_none[slot] = 1;
                    g->hdd_slot_locked[slot] = 1;
                    g->hdd_explicit[slot][0] = 0;
                    if (g->hdd_present[slot]) {
                        g->hdd_present[slot] = 0;
                        g->hdds[slot][0] = 0;
                        g->nhdd--;
                    }
                } else rx_add_explicit_hdd(g, hv, slot);
            }
        }

        /* Disks= a.dim;b.dim (relative to GAME\<CODE>\) wins for floppy
           order. A .hdf accidentally listed there is classified as HDD,
           never as a floppy. Without Disks=, scan and sort by filename. */
        int explicit_disks = rx_ini_get(ini, "Disks", v, sizeof v) && v[0];
        if (explicit_disks && (rx_ieq(v, "none") || rx_ieq(v, "off"))) {
            /* Pure-HDD boot test: suppress floppy scanning entirely. */
        } else if (explicit_disks) {
            char *save = NULL;
            for (char *tok = strtok_r(v, ";", &save); tok;
                 tok = strtok_r(NULL, ";", &save)) {
                while (*tok == ' ' || *tok == '\t') tok++;
                if (!*tok) continue;
                char path[RX_PATH];
                rx_resolve_media_path(g, tok, path, sizeof path);
                if (!rx_is_hdd_ext(path) || hdd_scan)
                    rx_add_media_path(g, path);
            }
        }

        /* Always scan once: it supplies floppies when Disks= is absent and
           classifies .hdf/.hdi/.hds even when Disks= is explicit. Explicit
           floppy order is preserved because scanned duplicates are ignored
           and no extra floppies are appended in that case. */
        {
            static char names[64][256];
            struct RxNames d = {names, 0, 64, 0, 1};
            rx_list_dir(g->dir, rx_collect, &d);
            /* Natural order Disk2 < Disk10, case-insensitive. An
               explicit Disks= list above is never re-sorted. */
            qsort(names, d.n, 256, rx_cmp_natural_str);
            for (int j = 0; j < d.n; j++) {
                char path[RX_PATH];
                rx_join(path, sizeof path, g->dir, names[j]);
                if (rx_is_floppy_ext(path)) {
                    if (!explicit_disks) rx_add_media_path(g, path);
                } else if (rx_is_hdd_ext(path)) {
                    if (hdd_scan) rx_add_media_path(g, path);
                } else {
                    rx_add_media_path(g, path); /* unsupported warning */
                }
            }
        }
        /* One subfolder deep for .hdf unpacked into a nested folder. */
        if (hdd_scan) rx_scan_hdds(g);
        rx_year_company_builtin(g);
        rx_game_status(root, g, settings);
        ng++;
    }
    return ng;
}


/* Small helpers for the explicit .hdi image handling below. */
static void rx_hd_report(char *report, size_t cap, const char *fmt, ...) {
    if (!report || !cap) return;
    size_t n = strlen(report);
    if (n >= cap - 1) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(report + n, cap - n, fmt, ap);
    va_end(ap);
}

/* Platform stat with mtime (seconds + opaque ticks). */
static int rx_hd_stat(const char *path, uint64_t *size, int *is_dir,
                      int64_t *mtime_sec, int64_t *mtime_ticks) {
#ifdef _WIN32
    wchar_t w[RX_PATH];
    rx_widen(path, w, RX_PATH);
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(w, GetFileExInfoStandard, &d)) return 0;
    if (is_dir) *is_dir = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (size) *size = ((uint64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow;
    int64_t ft = ((int64_t)d.ftLastWriteTime.dwHighDateTime << 32) |
                 d.ftLastWriteTime.dwLowDateTime; /* 100 ns since 1601 */
    if (mtime_ticks) *mtime_ticks = ft;
    if (mtime_sec) *mtime_sec = ft / 10000000 - 11644473600ll;
    return 1;
#else
    char p[RX_PATH];
    rx_copy(p, sizeof p, path);
    rx_native(p);
    struct stat st;
    if (stat(p, &st) != 0) return 0;
    if (is_dir) *is_dir = S_ISDIR(st.st_mode);
    if (size) *size = st.st_size > 0 ? (uint64_t)st.st_size : 0;
    if (mtime_sec) *mtime_sec = (int64_t)st.st_mtime;
#if defined(__APPLE__)
    if (mtime_ticks)
        *mtime_ticks = (int64_t)st.st_mtimespec.tv_sec * 1000000000ll +
                       st.st_mtimespec.tv_nsec;
#else
    if (mtime_ticks)
        *mtime_ticks = (int64_t)st.st_mtim.tv_sec * 1000000000ll +
                       st.st_mtim.tv_nsec;
#endif
    return 1;
#endif
}
static int rx_hd_replace_file(const char *from, const char *to) {
#ifdef _WIN32
    wchar_t wf[RX_PATH], wt[RX_PATH];
    rx_widen(from, wf, RX_PATH);
    rx_widen(to, wt, RX_PATH);
    return MoveFileExW(wf, wt,
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) != 0;
#else
    char f[RX_PATH], t[RX_PATH];
    rx_copy(f, sizeof f, from); rx_native(f);
    rx_copy(t, sizeof t, to); rx_native(t);
    return rename(f, t) == 0;
#endif
}

/* --- Explicit .hdi image on an HDD slot (F2 點選映像) ---
 * .hdi is an Anex86 container: 4096-byte header + raw disk payload.
 * The engine only inserts .hdf, so the payload is extracted to
 * saves\<CODE>\hddN-from-hdi.hdf and that cache is mounted; guest
 * writes go to the cache and are synced back into the .hdi payload
 * when the engine exits. A stamp file records source/cache size and
 * mtime so a newer .hdi re-extracts and an unchanged cache is never
 * written back over a newer original. Honest boundary: stripping the
 * header does not convert a PC-98 filesystem into a Human68k one --
 * the payload itself must be an X68000 disk. */
#define RX_HDI_HEADER 4096
static void rx_hdi_paths(const char *root, const RxGame *g, int slot,
                         char *cache, size_t ccap,
                         char *stamp, size_t scap) {
    char tmp[RX_PATH], dir[RX_PATH], leaf[64];
    rx_join(tmp, sizeof tmp, root, "saves");
    rx_join(dir, sizeof dir, tmp, g->code);
    if (cache) {
        snprintf(leaf, sizeof leaf, "hdd%d-from-hdi.hdf", slot + 1);
        rx_join(cache, ccap, dir, leaf);
    }
    if (stamp) {
        snprintf(leaf, sizeof leaf, "hdd%d-from-hdi.txt", slot + 1);
        rx_join(stamp, scap, dir, leaf);
    }
}
static int rx_hdi_slot_active(const RxGame *g, int slot) {
    return g->hdd_explicit[slot][0] &&
           rx_has_ext(g->hdd_explicit[slot],
                      (const char *[]){".hdi", NULL});
}
static int rx_hdi_any(const RxGame *g) {
    return rx_hdi_slot_active(g, 0) || rx_hdi_slot_active(g, 1);
}
static int rx_copy_range(const char *from, int64_t from_off,
                         const char *to, int64_t to_off, uint64_t bytes,
                         int append_truncate) {
    FILE *in = rx_fopen(from, "rb");
    if (!in) return 0;
    FILE *out = rx_fopen(to, append_truncate ? "wb" : "r+b");
    if (!out) { fclose(in); return 0; }
    int ok = fseeko(in, (off_t)from_off, SEEK_SET) == 0 &&
             fseeko(out, (off_t)to_off, SEEK_SET) == 0;
    unsigned char buf[65536];
    uint64_t left = bytes;
    while (ok && left) {
        size_t want = left > sizeof buf ? sizeof buf : (size_t)left;
        size_t got = fread(buf, 1, want, in);
        if (!got || fwrite(buf, 1, got, out) != got) ok = 0;
        else left -= got;
    }
    if (fclose(out) != 0) ok = 0;
    fclose(in);
    return ok && left == 0;
}
static int rx_hdi_stamp_save(const char *stamp, const char *src,
                             uint64_t src_size, int64_t src_ticks,
                             uint64_t cache_size, int64_t cache_ticks) {
    FILE *f = rx_fopen(stamp, "wb");
    if (!f) return 0;
    fprintf(f, "source=%s\nsrc_size=%llu\nsrc_ticks=%lld\n"
               "cache_size=%llu\ncache_ticks=%lld\n",
            src, (unsigned long long)src_size, (long long)src_ticks,
            (unsigned long long)cache_size, (long long)cache_ticks);
    return fclose(f) == 0;
}
static int rx_hdi_prepare_slot(const char *root, RxGame *g, int slot,
                               char *report, size_t cap) {
    if (!rx_hdi_slot_active(g, slot)) return 1;
    const char *src = g->hdd_explicit[slot];
    uint64_t src_size = 0;
    int64_t src_ticks = 0;
    if (!rx_hd_stat(src, &src_size, NULL, NULL, &src_ticks) ||
        src_size <= RX_HDI_HEADER) {
        rx_hd_report(report, cap,
                     "HDD%d HDI 映像不存在或太小：%s\n"
                     "請在 F2 重新點選映像。\n",
                     slot + 1, src);
        return 0;
    }
    char cache[RX_PATH], stamp[RX_PATH], dir[RX_PATH], tmp[RX_PATH];
    rx_hdi_paths(root, g, slot, cache, sizeof cache, stamp, sizeof stamp);
    rx_join(tmp, sizeof tmp, root, "saves");
    rx_join(dir, sizeof dir, tmp, g->code);
    if (!rx_mkdir_p(dir)) {
        rx_hd_report(report, cap, "無法建立 %s\n", dir);
        return 0;
    }
    char old_src[RX_PATH] = "", v[64];
    uint64_t old_src_size = 0, old_cache_size = 0;
    int64_t old_src_ticks = 0, old_cache_ticks = 0;
    rx_ini_get(stamp, "source", old_src, sizeof old_src);
    if (rx_ini_get(stamp, "src_size", v, sizeof v))
        old_src_size = strtoull(v, NULL, 10);
    if (rx_ini_get(stamp, "src_ticks", v, sizeof v))
        old_src_ticks = strtoll(v, NULL, 10);
    if (rx_ini_get(stamp, "cache_size", v, sizeof v))
        old_cache_size = strtoull(v, NULL, 10);
    if (rx_ini_get(stamp, "cache_ticks", v, sizeof v))
        old_cache_ticks = strtoll(v, NULL, 10);
    uint64_t cache_size = 0;
    int64_t cache_ticks = 0;
    int cache_exists = rx_hd_stat(cache, &cache_size, NULL, NULL,
                                  &cache_ticks);
    int cache_dirty = cache_exists &&
        (cache_size != old_cache_size || cache_ticks != old_cache_ticks);
    int source_changed = !rx_ieq(old_src, src) ||
                         old_src_size != src_size ||
                         old_src_ticks != src_ticks;
    if (!cache_exists || (source_changed && !cache_dirty)) {
        char tmp_cache[RX_PATH];
        snprintf(tmp_cache, sizeof tmp_cache, "%s.tmp", cache);
        if (!rx_copy_range(src, RX_HDI_HEADER, tmp_cache, 0,
                           src_size - RX_HDI_HEADER, 1) ||
            !rx_hd_replace_file(tmp_cache, cache)) {
            rx_remove_file(tmp_cache);
            rx_hd_report(report, cap,
                         "HDD%d HDI 準備失敗：%s\n", slot + 1, src);
            return 0;
        }
        rx_hd_stat(cache, &cache_size, NULL, NULL, &cache_ticks);
        rx_hdi_stamp_save(stamp, src, src_size, src_ticks,
                          cache_size, cache_ticks);
        rx_hd_report(report, cap,
                     "HDD%d HDI 已準備：%s"
                     "\n",
                     slot + 1, src, cache,
                     (unsigned long long)cache_size);
    } else if (source_changed && cache_dirty) {
        rx_hd_report(report, cap,
                     "HDD%d HDI 原檔與未同步的寫入同時變更，先用未同步的版本：%s"
                     "\n",
                     slot + 1, src);
    }
    if (!g->hdd_present[slot]) g->nhdd++;
    rx_copy(g->hdds[slot], RX_PATH, cache);
    g->hdd_present[slot] = 1;
    g->hdd_slot_locked[slot] = 1;
    return 1;
}
static int rx_hdi_prepare(const char *root, RxGame *g,
                          char *report, size_t cap) {
    for (int slot = 0; slot < RX_MAX_HDDS; slot++)
        if (!rx_hdi_prepare_slot(root, g, slot, report, cap)) return 0;
    return 1;
}
static int rx_hdi_writeback_slot(const char *root, RxGame *g, int slot,
                                 char *report, size_t cap,
                                 int *changed_out) {
    if (changed_out) *changed_out = 0;
    if (!rx_hdi_slot_active(g, slot)) return 1;
    const char *src = g->hdd_explicit[slot];
    char cache[RX_PATH], stamp[RX_PATH], v[64];
    rx_hdi_paths(root, g, slot, cache, sizeof cache, stamp, sizeof stamp);
    uint64_t cache_size = 0, old_cache_size = 0, src_size = 0;
    int64_t cache_ticks = 0, old_cache_ticks = 0, src_ticks = 0;
    if (!rx_hd_stat(cache, &cache_size, NULL, NULL, &cache_ticks))
        return 1;
    if (rx_ini_get(stamp, "cache_size", v, sizeof v))
        old_cache_size = strtoull(v, NULL, 10);
    if (rx_ini_get(stamp, "cache_ticks", v, sizeof v))
        old_cache_ticks = strtoll(v, NULL, 10);
    if (cache_size == old_cache_size && cache_ticks == old_cache_ticks)
        return 1; /* guest never wrote */
    if (!rx_hd_stat(src, &src_size, NULL, NULL, &src_ticks) ||
        src_size <= RX_HDI_HEADER) {
        rx_hd_report(report, cap,
                     "HDD%d HDI 原檔不見了，未同步：%s"
                     "\n", slot + 1, src, cache);
        return 0;
    }
    uint64_t payload = src_size - RX_HDI_HEADER;
    if (cache_size != payload) {
        rx_hd_report(report, cap,
                     "HDD%d HDI 大小變了，未同步。"
                     "\n",
                     slot + 1, (unsigned long long)cache_size,
                     (unsigned long long)payload);
        return 0;
    }
    if (!rx_copy_range(cache, 0, src, RX_HDI_HEADER, payload, 0)) {
        rx_hd_report(report, cap,
                     "HDD%d HDI 同步失敗：%s\n",
                     slot + 1, src);
        return 0;
    }
    rx_hd_stat(src, &src_size, NULL, NULL, &src_ticks);
    rx_hdi_stamp_save(stamp, src, src_size, src_ticks,
                      cache_size, cache_ticks);
    rx_hd_report(report, cap,
                 "HDD%d HDI 已同步回原檔：%s\n",
                 slot + 1, src);
    if (changed_out) *changed_out = 1;
    return 1;
}
static int rx_hdi_writeback_after(const char *root, RxGame *g,
                                  char *report, size_t cap,
                                  int *changed_out) {
    int total = 0, ok = 1;
    for (int slot = 0; slot < RX_MAX_HDDS; slot++) {
        int changed = 0;
        if (!rx_hdi_writeback_slot(root, g, slot, report, cap, &changed))
            ok = 0;
        total += changed;
    }
    if (changed_out) *changed_out = total;
    return ok;
}

/* ---------- command line (verified neetan media flags) ---------- */
static void rx_append_quoted(char *out, size_t cap, const char *arg) {
    size_t n = strlen(out);
    if (n) snprintf(out + n, cap - n, " ");
    n = strlen(out);
    snprintf(out + n, cap - n, "\"%s\"", arg);
}
static void rx_append_option_path(char *out, size_t cap, const char *option,
                                  const char *path) {
    size_t n = strlen(out);
    snprintf(out + n, cap - n, " %s", option);
    rx_append_quoted(out, cap, path);
}
static const char *rx_effective_machine(const RxGame *g,
                                        const RxSettings *s) {
    (void)g; (void)s;
    return "x68000";
}
static const char *rx_engine_machine_name(const char *m) {
    (void)m;
    return "X68000";
}
static const char *rx_effective_midi_mode(const RxGame *g, const RxSettings *s) {
    return g->midi_mode[0] ? g->midi_mode : s->midi_mode;
}
/* After Burner II moves only with the mouse (or Cyber Stick); the
   digital pad and keyboard cannot move the plane at all. Default it
   to auto-capture even when the user's old Info has no MouseCapture=
   line yet. */
static int rx_mouse_capture_on(const RxGame *g) {
    if (g->mouse_capture >= 0) return g->mouse_capture;
    return rx_ieq(rx_canonical_code(g->code), "ABURNER2_X68K");
}
/* Effective load acceleration: per-game Info LoadAccel=/BootWarp=
   wins; otherwise the F2 global, whose default is boot (on for every
   game). F2 off really means off -- no per-game built-in overrides
   it any more. The engine boot warp fast-forwards IPL/Human68k/
   driver/disk waits and stops at the title / music-select /
   wait-for-input screen; it never skips a choice. */
static const char *rx_effective_load_accel(const RxGame *g,
                                           const RxSettings *s) {
    if (g->load_accel[0]) return rx_load_accel_canonical(g->load_accel);
    if (g->boot_warp >= 0) return g->boot_warp ? "boot" : "off";
    return rx_load_accel_canonical(s->load_accel);
}
static int rx_boot_warp_on(const RxGame *g, const RxSettings *s) {
    const char *m = rx_effective_load_accel(g, s);
    return rx_ieq(m, "auto") || rx_ieq(m, "boot");
}
static const char *rx_effective_filter(const RxGame *g, const RxSettings *s) {
    return rx_filter_canonical(g->filter[0] ? g->filter : s->filter);
}
/* Effective CRT parameters: per-game Info override wins over F2 global. */
static int rx_crt_scan(const RxGame *g, const RxSettings *s) {
    return g->crt_scan >= 0 ? g->crt_scan : s->crt_scan;
}
static int rx_crt_curve(const RxGame *g, const RxSettings *s) {
    return g->crt_curve >= 0 ? g->crt_curve : s->crt_curve;
}
static int rx_crt_mask(const RxGame *g, const RxSettings *s) {
    return g->crt_mask >= 0 ? g->crt_mask : s->crt_mask;
}
static int rx_crt_glow(const RxGame *g, const RxSettings *s) {
    return g->crt_glow >= 0 ? g->crt_glow : s->crt_glow;
}
static int rx_crt_vignette(const RxGame *g, const RxSettings *s) {
    return g->crt_vignette >= 0 ? g->crt_vignette : s->crt_vignette;
}
static void rx_build_command(const char *root, const RxGame *g,
                             const RxSettings *s, char *out, size_t cap) {
    char engine[RX_PATH], tmp[RX_PATH];
    rx_join(tmp, sizeof tmp, root, "engines");
    rx_join(engine, sizeof engine, tmp, "neetan.exe");
    out[0] = 0;
    rx_append_quoted(out, cap, engine);
    /* Engine root = engines\ (neetan.conf, config\, roms\ live there). */
    {
        char settings[RX_PATH];
        rx_join(settings, sizeof settings, tmp, "neetan.conf");
        size_t n = strlen(out);
        snprintf(out + n, cap - n, " --settings");
        rx_append_quoted(out, cap, settings);
    }
    /* Machine model: F2/Info value mapped to the engine name. */
    {
        const char *m = rx_effective_machine(g, s);
        size_t n = strlen(out);
        snprintf(out + n, cap - n, " --machine %s",
                 rx_engine_machine_name(m));
    }
    /* Complete filter list: Original/Bilinear/Pixelart disable CRT and
       select the matching engine scaling mode; CRT enables the shader.
       Always pass both switches explicitly so a stale engine config can
       never leave CRT on after the user chooses Original. CRT parameters
       (SSF2T-style) still travel with every mode, ready for Right Ctrl+C. */
    {
        const char *filter = rx_effective_filter(g, s);
        const char *scaling = rx_ieq(filter, "original") ? "nearest" :
                              rx_ieq(filter, "bilinear") ? "bilinear" :
                              "pixelart";
        size_t n = strlen(out);
        /* Aspect is always 4:3 (the X68000 monitor shape): explicit so a
           stale engine config aspect-mode=1:1 cannot pillarbox the
           picture inside a 4:3 window. Window mode and backend are
           explicit for the same reason (Chang 2026-12-15 4:3 rule):
           a stale window-mode=fullscreen in engines config must not
           start the game fullscreen instead of in the default 4:3
           window, and a stale backend=legacy must not silently drop
           the CRT filter (the legacy renderer has no CRT shader; the
           modern backend still falls back to it by itself when the
           GPU API is unavailable). Fullscreen stays Alt+Enter /
           Right Ctrl+Enter in the engine, where the picture is
           centered 4:3 with solid side bars. */
        snprintf(out + n, cap - n,
                 " --aspect-mode 4:3 --window-mode windowed"
                 " --backend modern --crt %s --scaling %s"
                 " --crt-scan %d --crt-curve %d --crt-mask %s"
                 " --crt-glow %s --crt-vignette %s",
                 rx_ieq(filter, "crt") ? "on" : "off", scaling,
                 rx_crt_scan(g, s), rx_crt_curve(g, s),
                 rx_crt_mask(g, s) ? "on" : "off",
                 rx_crt_glow(g, s) ? "on" : "off",
                 rx_crt_vignette(g, s) ? "on" : "off");
    }
    /* Per-game MidiMode= wins over the F2 global: FM-only titles
       (After Burner II, Bubble Bobble) set off so no MIDI board is
       installed and nobody wonders why the SC-8850 stays silent;
       Garou Special / SF2CE set external (SC-8850). Dracula has no
       per-game override, so F2 MidiMode=mt32 gives it the built-in
       Munt MT-32 (user ROMs in engines\roms\mt32\, game menu picks
       2 = LA) while external keeps SC-8850 (menu picks 3 = SC-55).
       off/internal both mean built-in FM/ADPCM only. */
    {
        const char *mode = rx_effective_midi_mode(g, s);
        if (rx_ieq(mode, "mt32")) {
            char roms[RX_PATH], tmp2[RX_PATH];
            rx_join(tmp2, sizeof tmp2, root, "engines");
            rx_join(tmp, sizeof tmp, tmp2, "roms");
            rx_join(roms, sizeof roms, tmp, "mt32");
            size_t n = strlen(out);
            snprintf(out + n, cap - n, " --midi mt32 --mt32-roms");
            rx_append_quoted(out, cap, roms);
        } else if (rx_ieq(mode, "external")) {
            const char *dev = g->midi_device[0] ? g->midi_device : s->midi_device;
            size_t n = strlen(out);
            snprintf(out + n, cap - n, " --midi external --midi-device");
            rx_append_quoted(out, cap, dev);
        } else if (rx_ieq(mode, "internal") || rx_ieq(mode, "off")) {
            size_t n = strlen(out);
            snprintf(out + n, cap - n, " --midi none"); /* internal FM only */
        }
    }
    /* MIDI In (F2 dropdown, default None): only a real selection is
       passed, so None opens no host input device at all. Selecting a
       keyboard installs the CZ-6BM1 card in the engine even when
       MidiMode is off/mt32, so Human68k sequencers/MMDSP can record. */
    if (s->midi_in_device[0] && !rx_ieq(s->midi_in_device, "None")) {
        size_t n = strlen(out);
        snprintf(out + n, cap - n, " --midi-in-device");
        rx_append_quoted(out, cap, s->midi_in_device);
    }
    /* Mouse capture is always explicit so a stale engines config can
       never trap the mouse in a pad game, and a mouse game never
       starts unresponsive. Right Ctrl+M releases in the engine. */
    {
        size_t n = strlen(out);
        snprintf(out + n, cap - n, " --mouse-capture %s",
                 rx_mouse_capture_on(g) ? "on" : "off");
    }
    /* Load acceleration is always explicit (launcher + engine ship
       together): default boot (on), F2 off/auto/manual respected;
       warp mutes audio+MIDI so notes never burst, and stops at the
       title / music-select / input screen. */
    {
        size_t n = strlen(out);
        snprintf(out + n, cap - n, " --load-accel %s",
                 rx_effective_load_accel(g, s));
    }
    /* Per-game Joypad=md6 selects the Mega Drive 6-button pad protocol
       (Chernobyl-adapter wiring) on both PPI ports; unset keeps the
       engine's normal two-button pad. */
    if (g->joypad[0]) {
        size_t n = strlen(out);
        snprintf(out + n, cap - n, " --x68k-pad %s",
                 rx_ieq(g->joypad, "capcom6") ? "capcom6" : rx_ieq(g->joypad, "md6") ? "md6" : "2button");
    }
    /* Full disk list to BOTH drives, identical order: the engine
       starts Disk 1 in FDD1 and Disk 2 in FDD2 from that same list,
       and the mount window's Next button can put any later disk into
       either drive. (One-disk game: FDD2 gets the list too and the
       engine leaves it empty, since there is no Disk 2.) */
    for (int i = 0; i < g->ndisk; i++)
        rx_append_option_path(out, cap, "--fdd1", g->disks[i]);
    for (int i = 0; i < g->ndisk; i++)
        rx_append_option_path(out, cap, "--fdd2", g->disks[i]);
    if (g->hdd_present[0])
        rx_append_option_path(out, cap, "--hdd1", g->hdds[0]);
    if (g->hdd_present[1])
        rx_append_option_path(out, cap, "--hdd2", g->hdds[1]);
}


/* ---------- BIOS (ROM set) gate ----------
   The engine matches ROMs by BLAKE3 content hash. The launcher
   gates on presence-by-size (CGROM + the two IPL halves) so a
   missing ROM prompts instead of fake-launching; the engine still
   does the real BLAKE3 verification. */
typedef struct {
    const char *name;     /* canonical file name to tell the user */
    const char *role;     /* what it is */
    uint64_t size;        /* exact bytes */
    const char *blake3;   /* expected content hash (engine doc/roms.md) */
} RxRomSlot;
static const RxRomSlot rx_rom_cgrom =
    {"cgrom.dat", "CGROM 字形", 768u * 1024u,
     "095cfc5c21d704cce7340982b717dadc9fa20bfb86637ce9a594af88c87dc6b8"};
static const RxRomSlot rx_roms_x68000[] = {
    {"rh-ix0897cezz.ic12", "原版 IPL even half (IC12)", 64u * 1024u,
     "50f6e84f88feb32e1cf2421ea6376fed44851c269f8bd48706c2e8061ceba313"},
    {"rh-ix0898cezz.ic11", "原版 IPL odd half (IC11)", 64u * 1024u,
     "2bc789c7b172ebbe70d5099a9b8820653234e26cb5f7b4a171b4d73ee647ddaa"},
};
struct RxRomScan { char dir[RX_PATH]; uint64_t sizes[64]; char names[64][256]; int n; };
static int rx_rom_scan_cb(const char *name, int is_dir, void *ctx) {
    struct RxRomScan *c = (struct RxRomScan *)ctx;
    if (is_dir || c->n >= 64) return 0;
    char path[RX_PATH];
    rx_join(path, sizeof path, c->dir, name);
    uint64_t size = 0;
    int d = 1;
    if (rx_stat_path(path, &size, &d) && !d) {
        c->sizes[c->n] = size;
        rx_copy(c->names[c->n], 256, name);
        c->n++;
    }
    return 1;
}
/* Returns missing-slot count; writes a human report (UTF-8) into out.
   Each required slot consumes one distinct size-matching file, so the
   two 64 KiB IPL halves need two files. */
static int rx_bios_report(const char *root, const char *machine,
                          char *out, size_t cap) {
    (void)machine;
    const RxRomSlot *slots = rx_roms_x68000;
    int nslots = 2;
    char tmp[RX_PATH], tmp2[RX_PATH], romdir[RX_PATH];
    rx_join(tmp, sizeof tmp, root, "engines");
    rx_join(tmp2, sizeof tmp2, tmp, "roms");
    rx_join(romdir, sizeof romdir, tmp2, "x68k");
    struct RxRomScan scan;
    memset(&scan, 0, sizeof scan);
    rx_copy(scan.dir, sizeof scan.dir, romdir);
    rx_list_dir(romdir, rx_rom_scan_cb, &scan);
    int used[64] = {0};
    int missing = 0;
    out[0] = 0;
    const RxRomSlot *all[3];
    all[0] = &rx_rom_cgrom; all[1] = &slots[0]; all[2] = &slots[1];
    for (int i = 0; i < 1 + nslots; i++) {
        int found = -1;
        /* Canonical name + exact size first; size-only fallback
           accepts other dump names, but a file carrying another
           slot's canonical name never fills this slot. */
        static const char *known[] = {
            "cgrom.dat", "rh-ix0897cezz.ic12", "rh-ix0898cezz.ic11",
            NULL};
        for (int j = 0; j < scan.n && found < 0; j++)
            if (!used[j] && scan.sizes[j] == all[i]->size &&
                rx_ieq(scan.names[j], all[i]->name)) found = j;
        for (int j = 0; j < scan.n && found < 0; j++) {
            if (used[j] || scan.sizes[j] != all[i]->size) continue;
            int other_known = 0;
            for (int k = 0; known[k]; k++)
                if (rx_ieq(scan.names[j], known[k])) other_known = 1;
            if (!other_known) found = j;
        }
        if (found >= 0) { used[found] = 1; continue; }
        missing++;
        size_t n = strlen(out);
        snprintf(out + n, cap - n,
                 "缺 %s（%s，%llu bytes）\n  BLAKE3 %s\n",
                 all[i]->name, all[i]->role,
                 (unsigned long long)all[i]->size, all[i]->blake3);
    }
    if (missing) {
        size_t n = strlen(out);
        snprintf(out + n, cap - n,
                 "放置路徑：engines\\roms\\x68k\\（檔名不拘，引擎以 BLAKE3 "
                 "內容比對；上列為慣用檔名）\n"
                 "需要 CGROM + IPL even/odd，缺檔不啟動。");
    } else {
        snprintf(out, cap, "BIOS 齊（CGROM + IPL even/odd，大小比對通過；"
                 "引擎啟動時再以 BLAKE3 驗內容）");
    }
    return missing;
}

/* ---------- MT-32 ROM gate ----------
   Built-in Munt needs one control ROM + one PCM ROM in
   engines\roms\mt32\ (user-supplied, never packaged). The engine
   loader reads only .rom files and identifies them by size + BLAKE3;
   the launcher gates on presence-by-size like the BIOS gate, so a
   missing ROM prompts instead of fake-launching into silence.
   Accepted sizes: control 64 KiB (MT-32 v1 / CM-32L) or 128 KiB
   (MT-32 v2), or two 32 KiB control halves; PCM 512 KiB (MT-32) or
   1 MiB (CM-32L/LAPC-I), or two 256 KiB PCM halves. A lone 512 KiB
   file counts as PCM (the common MT32_PCM.ROM), not as a CM-32L
   half, unless a second 512 KiB file is also present. */
static int rx_mt32_report(const char *root, char *out, size_t cap) {
    char tmp[RX_PATH], tmp2[RX_PATH], romdir[RX_PATH];
    rx_join(tmp, sizeof tmp, root, "engines");
    rx_join(tmp2, sizeof tmp2, tmp, "roms");
    rx_join(romdir, sizeof romdir, tmp2, "mt32");
    struct RxRomScan scan;
    memset(&scan, 0, sizeof scan);
    rx_copy(scan.dir, sizeof scan.dir, romdir);
    rx_list_dir(romdir, rx_rom_scan_cb, &scan);
    int n32 = 0, n64 = 0, n128 = 0, n256 = 0, n512 = 0, n1024 = 0, nrom = 0;
    for (int i = 0; i < scan.n; i++) {
        const char *dot = strrchr(scan.names[i], '.');
        if (!dot || !rx_ieq(dot, ".rom")) continue;
        nrom++;
        switch (scan.sizes[i]) {
        case 32u * 1024u: n32++; break;
        case 64u * 1024u: n64++; break;
        case 128u * 1024u: n128++; break;
        case 256u * 1024u: n256++; break;
        case 512u * 1024u: n512++; break;
        case 1024u * 1024u: n1024++; break;
        }
    }
    int have_control = n64 >= 1 || n128 >= 1 || n32 >= 2;
    int have_pcm = n512 >= 1 || n1024 >= 1 || n256 >= 2;
    if (have_control && have_pcm) {
        snprintf(out, cap,
                 "MT-32 ROM 齊（engines\\roms\\mt32\\ 內 .rom %d 檔，"
                 "大小比對通過；引擎啟動時再以 BLAKE3 驗型號）", nrom);
        return 0;
    }
    out[0] = 0;
    if (!have_control) {
        size_t n = strlen(out);
        snprintf(out + n, cap - n,
                 "缺 MT-32 control ROM（64 KiB，如 MT32_CONTROL.ROM；"
                 "或 128 KiB v2 / 兩片 32 KiB halves）\n");
    }
    if (!have_pcm) {
        size_t n = strlen(out);
        snprintf(out + n, cap - n,
                 "缺 MT-32 PCM ROM（512 KiB，如 MT32_PCM.ROM；"
                 "或 CM-32L 1 MiB / 兩片 256 KiB halves）\n");
    }
    {
        size_t n = strlen(out);
        snprintf(out + n, cap - n,
                 "放置路徑：engines\\roms\\mt32\\（副檔名須為 .rom，"
                 "檔名不拘，引擎以 BLAKE3 內容比對）。\n"
                 "MidiMode=mt32 需要自備 ROM pair，缺檔不啟動（不假啟動）；"
                 "不想用 MT-32 可把 F2 MidiMode 改回 external，"
                 "惡魔城音源選單選 3 走 SC-8850。");
    }
    return (!have_control) + (!have_pcm);
}

#ifndef _WIN32
/* ---------- native self-test ---------- */
static int rx_count_substr(const char *s, const char *needle) {
    int n = 0;
    size_t len = strlen(needle);
    while ((s = strstr(s, needle)) != NULL) { n++; s += len; }
    return n;
}
static int rx_selftest_command(const RxSettings *s, int ndisk, int with_hdd,
                               const char *label) {
    static RxGame g;
    static char cmd[RX_COMMAND];
    memset(&g, 0, sizeof g);
    g.boot_warp = -1;
    g.mouse_capture = -1;
    g.crt_scan = g.crt_curve = g.crt_mask = g.crt_glow = g.crt_vignette = -1;
    rx_copy(g.code, sizeof g.code, "SELFTEST");
    rx_copy(g.dir, sizeof g.dir, "GAME\\SELFTEST");
    for (int i = 0; i < ndisk; i++)
        snprintf(g.disks[g.ndisk++], RX_PATH, "GAME\\SELFTEST\\Disk%d.dim", i + 1);
    if (with_hdd) {
        rx_copy(g.hdds[0], RX_PATH, "GAME\\SELFTEST\\MiSTer-SASI.hdf");
        g.hdd_present[0] = 1;
        g.nhdd = 1;
    }
    rx_build_command(".", &g, s, cmd, sizeof cmd);
    /* Full list to both drives: N disks => N --fdd1 and N --fdd2. */
    int expect_fdd1 = ndisk;
    int expect_fdd2 = ndisk;
    int ok = rx_count_substr(cmd, "--fdd1 ") == expect_fdd1 &&
             rx_count_substr(cmd, "--fdd2 ") == expect_fdd2 &&
             rx_count_substr(cmd, "--hdd1 ") == (with_hdd ? 1 : 0) &&
             !strstr(cmd, ".hdi");
    if (ndisk >= 1)
        ok = ok && rx_count_substr(cmd, "Disk1.dim") == 2 &&
             strstr(cmd, "--fdd1 \"GAME\\SELFTEST\\Disk1.dim\"") &&
             strstr(cmd, "--fdd2 \"GAME\\SELFTEST\\Disk1.dim\"");
    if (ndisk >= 2)
        ok = ok && rx_count_substr(cmd, "Disk2.dim") == 2 &&
             strstr(cmd, "--fdd2 \"GAME\\SELFTEST\\Disk2.dim\"");
    if (ndisk >= 3)
        ok = ok && rx_count_substr(cmd, "Disk3.dim") == 2;
    if (ndisk >= 5)
        ok = ok && rx_count_substr(cmd, "Disk5.dim") == 2;
    printf("%s %s\n  %s\n", ok ? "PASS" : "FAIL", label, cmd);
    return ok;
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : ".";
    RxSettings s;
    rx_settings_load(root, &s);
    printf("settings: MidiMode=%s MidiDevice=%s MidiInDevice=%s Machine=%s "
           "LoadAccel=%s Language=%s Filter=%s CrtScan=%d CrtCurve=%d CrtMask=%s CrtGlow=%s CrtVignette=%s PerfTier=%d MountWindow=%s\n",
           s.midi_mode, s.midi_device, s.midi_in_device, s.machine,
           s.load_accel, s.language, rx_filter_canonical(s.filter),
           s.crt_scan, s.crt_curve,
           s.crt_mask ? "on" : "off", s.crt_glow ? "on" : "off",
           s.crt_vignette ? "on" : "off", s.perf_tier,
           s.mount_window ? "on" : "off");
    static RxGame games[RX_MAX_GAMES];
    int n = rx_scan_games(root, &s, games, RX_MAX_GAMES);
    printf("games: %d\n", n);
    for (int i = 0; i < n; i++) {
        static char cmd[RX_COMMAND];
        rx_build_command(root, &games[i], &s, cmd, sizeof cmd);
        printf("[%s] %s floppies=%d hdds=%d unsupported=%d cover=%d\n  %s\n",
               games[i].code, games[i].title, games[i].ndisk,
               games[i].nhdd, games[i].nunsupported, games[i].has_cover, cmd);
        for (int j = 0; j < games[i].nunsupported; j++)
            printf("  unsupported HDD image (not passed): %s\n",
                   games[i].unsupported[j]);
    }
    int ok = rx_is_floppy_ext("a.DIM") && rx_is_floppy_ext("b.xdf") &&
             rx_is_hdd_ext("c.HDF") && !rx_is_floppy_ext("c.hdf") &&
             rx_is_unsupported_hdd_ext("d.hdi") &&
             rx_is_unsupported_hdd_ext("e.hds") &&
             !rx_is_media_ext("f.txt") && !rx_is_media_ext("g.iso") && rx_ieq("SC-8850", "sc-8850");
    printf("%s self-test extension classification\n", ok ? "PASS" : "FAIL");
    ok = rx_selftest_command(&s, 2, 0, "2 floppies: full list x2 (--fdd1 x2, --fdd2 x2)") && ok;
    ok = rx_selftest_command(&s, 3, 0, "3 floppies: full list x2 (3+3)") && ok;
    ok = rx_selftest_command(&s, 5, 0, "5 floppies: full list x2 (5+5)") && ok;
    ok = rx_selftest_command(&s, 0, 1, "HDD only: --hdd1, no floppy") && ok;
    ok = rx_selftest_command(&s, 2, 1, "2 floppies + MiSTer SASI .hdf") && ok;
    {
        const char *machines[] = {"x68000"};
        for (int i = 0; i < 1; i++) {
            static char report[4096];
            int missing = rx_bios_report(root, machines[i], report, sizeof report);
            printf("bios[%s] missing=%d\n%s\n", machines[i], missing, report);
        }
        /* Per-game MidiMode/Joypad command checks. */
        static RxGame g;
        static char cmd[RX_COMMAND];
        memset(&g, 0, sizeof g);
            g.boot_warp = -1;
        g.mouse_capture = -1;
        g.crt_scan = g.crt_curve = g.crt_mask = g.crt_glow =
            g.crt_vignette = -1;
        rx_copy(g.code, sizeof g.code, "SELFTEST");
        rx_copy(g.dir, sizeof g.dir, "GAME\\SELFTEST");
        rx_copy(g.midi_mode, sizeof g.midi_mode, "off");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        int ok2 = strstr(cmd, "--midi none") && !strstr(cmd, "--midi external");
        printf("%s self-test per-game MidiMode=off -> --midi none\n  %s\n",
               ok2 ? "PASS" : "FAIL", cmd);
        ok = ok2 && ok;
        rx_copy(g.midi_mode, sizeof g.midi_mode, "external");
        rx_copy(g.midi_device, sizeof g.midi_device, "USB MIDI");
        rx_copy(g.joypad, sizeof g.joypad, "md6");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = strstr(cmd, "--midi external") && strstr(cmd, "--x68k-pad md6");
        printf("%s self-test per-game MidiMode=external + Joypad=md6\n  %s\n",
               ok2 ? "PASS" : "FAIL", cmd);
        ok = ok2 && ok;
        rx_copy(g.midi_mode, sizeof g.midi_mode, "mt32");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = strstr(cmd, "--midi mt32 --mt32-roms") &&
              strstr(cmd, "roms") && strstr(cmd, "mt32") &&
              !strstr(cmd, "--midi external");
        printf("%s self-test per-game MidiMode=mt32 -> --midi mt32 --mt32-roms\n  %s\n",
               ok2 ? "PASS" : "FAIL", cmd);
        ok = ok2 && ok;
        {
            static char report[4096];
            int missing = rx_mt32_report(root, report, sizeof report);
            printf("mt32 missing=%d\n%s\n", missing, report);
        }
        /* MIDI In: default None passes nothing; a selection passes
           --midi-in-device even with MidiMode=off. */
        {
            RxSettings s2 = s;
            rx_copy(s2.midi_in_device, sizeof s2.midi_in_device, "None");
            rx_copy(g.midi_mode, sizeof g.midi_mode, "off");
            rx_build_command(".", &g, &s2, cmd, sizeof cmd);
            ok2 = strstr(cmd, "--midi none") && !strstr(cmd, "--midi-in-device");
            printf("%s self-test MidiInDevice=None -> no --midi-in-device\n  %s\n",
                   ok2 ? "PASS" : "FAIL", cmd);
            ok = ok2 && ok;
            rx_copy(s2.midi_in_device, sizeof s2.midi_in_device, "USB MIDI");
            rx_build_command(".", &g, &s2, cmd, sizeof cmd);
            ok2 = strstr(cmd, "--midi none") &&
                  strstr(cmd, "--midi-in-device \"USB MIDI\"");
            printf("%s self-test MidiInDevice selected + MidiMode=off -> card via --midi-in-device\n  %s\n",
                   ok2 ? "PASS" : "FAIL", cmd);
            ok = ok2 && ok;
            rx_copy(g.midi_mode, sizeof g.midi_mode, "mt32");
        }
        /* CRT parameters: F2 defaults, then per-game Info override. */
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = strstr(cmd, "--crt-scan ") && strstr(cmd, "--crt-curve ") &&
              strstr(cmd, "--crt-mask ") && strstr(cmd, "--crt-glow ") &&
              strstr(cmd, "--crt-vignette ");
        printf("%s self-test CRT params passed to engine\n  %s\n",
               ok2 ? "PASS" : "FAIL", cmd);
        ok = ok2 && ok;
        g.crt_scan = 0; g.crt_curve = 100; g.crt_mask = 0;
        g.crt_glow = 0; g.crt_vignette = 0;
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = strstr(cmd, "--crt-scan 0 --crt-curve 100 --crt-mask off"
                          " --crt-glow off --crt-vignette off") != NULL;
        printf("%s self-test per-game CRT override\n  %s\n",
               ok2 ? "PASS" : "FAIL", cmd);
        ok = ok2 && ok;
        /* Complete filter list: every F2 choice maps to explicit engine
           CRT + scaling switches; per-game Info wins over F2 global. */
        {
            const struct { const char *filter; const char *expect; } filters[] = {
                {"original", "--crt off --scaling nearest"},
                {"bilinear", "--crt off --scaling bilinear"},
                {"pixelart", "--crt off --scaling pixelart"},
                {"crt", "--crt on --scaling pixelart"},
            };
            ok2 = 1;
            for (size_t i = 0; i < sizeof filters / sizeof filters[0]; i++) {
                rx_copy(g.filter, sizeof g.filter, filters[i].filter);
                rx_build_command(".", &g, &s, cmd, sizeof cmd);
                ok2 = ok2 && strstr(cmd, filters[i].expect) != NULL &&
                      strstr(cmd, "--aspect-mode 4:3") != NULL &&
                      strstr(cmd, "--window-mode windowed") != NULL &&
                      strstr(cmd, "--backend modern") != NULL;
            }
            g.filter[0] = 0;
            printf("%s self-test filter list original/bilinear/pixelart/crt\n  %s\n",
                   ok2 ? "PASS" : "FAIL", cmd);
            ok = ok2 && ok;
        }
        /* Mouse capture: pad game explicit off, After Burner built-in
           on (old Info without the key), Info override wins. */
        g.mouse_capture = -1;
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = strstr(cmd, "--mouse-capture off") != NULL;
        rx_copy(g.code, sizeof g.code, "AFTERBURNER2_X68K");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = ok2 && strstr(cmd, "--mouse-capture on") != NULL;
        g.mouse_capture = 0;
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = ok2 && strstr(cmd, "--mouse-capture off") != NULL;
        g.mouse_capture = 1;
        rx_copy(g.code, sizeof g.code, "SELFTEST");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = ok2 && strstr(cmd, "--mouse-capture on") != NULL;
        printf("%s self-test mouse capture default/override\n  %s\n",
               ok2 ? "PASS" : "FAIL", cmd);
        ok = ok2 && ok;
        /* Load acceleration: DEFAULT ON (boot) for every game when
           nothing is set; explicit F2/ini off is respected (even for
           Dracula / HDD boot); Info LoadAccel=/BootWarp= wins;
           legacy BootWarp=on still maps to boot. Ini compat: a
           settings file with no LoadAccel/BootWarp keys loads as
           boot, one with LoadAccel=off loads as off. */
        {
            RxSettings def;
            rx_settings_default(&def);
            ok2 = !strcmp(def.load_accel, "auto") && def.boot_warp == 1 &&
                  def.perf_tier == 1 && !strcmp(def.filter, "original");
            char fxdir[] = "/tmp/retrox68k-accel-selftest";
            rx_mkdir_p(fxdir);
            char inipath[RX_PATH];
            snprintf(inipath, sizeof inipath, "%s/RetroX68K.ini", fxdir);
            FILE *f = rx_fopen(inipath, "wb");
            fputs("[RetroX68K]\nMidiMode=external\n", f); fclose(f);
            RxSettings loaded;
            rx_settings_load(fxdir, &loaded);
            ok2 = ok2 && !strcmp(loaded.load_accel, "auto") &&
                  loaded.perf_tier == 1;
            f = rx_fopen(inipath, "wb");
            fputs("[RetroX68K]\nLoadAccel=off\nBootWarp=off\n", f);
            fclose(f);
            rx_settings_load(fxdir, &loaded);
            ok2 = ok2 && !strcmp(loaded.load_accel, "off");
            f = rx_fopen(inipath, "wb");
            fputs("[RetroX68K]\nBootWarp=off\n", f); fclose(f);
            rx_settings_load(fxdir, &loaded);
            ok2 = ok2 && !strcmp(loaded.load_accel, "off");
        }
        g.boot_warp = -1; g.load_accel[0] = 0;
        rx_copy(s.load_accel, sizeof s.load_accel, "boot");
        s.boot_warp = 1;
        rx_copy(g.code, sizeof g.code, "GAROU_X68K");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = ok2 && strstr(cmd, "--load-accel boot") != NULL;
        rx_copy(s.load_accel, sizeof s.load_accel, "off");
        s.boot_warp = 0;
        rx_copy(g.code, sizeof g.code, "DRACULA_X68K");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = ok2 && strstr(cmd, "--load-accel off") != NULL;
        rx_copy(s.load_accel, sizeof s.load_accel, "auto");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = ok2 && strstr(cmd, "--load-accel auto") != NULL;
        rx_copy(s.load_accel, sizeof s.load_accel, "manual");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = ok2 && strstr(cmd, "--load-accel manual") != NULL;
        rx_copy(s.load_accel, sizeof s.load_accel, "boot");
        rx_copy(g.load_accel, sizeof g.load_accel, "off");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = ok2 && strstr(cmd, "--load-accel off") != NULL;
        g.load_accel[0] = 0; g.boot_warp = 1;
        rx_copy(s.load_accel, sizeof s.load_accel, "off");
        rx_copy(g.code, sizeof g.code, "GAROU_X68K");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = ok2 && strstr(cmd, "--load-accel boot") != NULL;
        g.boot_warp = -1;
        ok2 = ok2 && !strcmp(rx_language_canonical("ja"), "ja") &&
              !strcmp(rx_language_canonical("en"), "en") &&
              !strcmp(rx_language_canonical("xx"), "zh-TW");
        printf("%s self-test load-accel default auto (efficiency tier) / explicit off respected + language\n  %s\n",
               ok2 ? "PASS" : "FAIL", cmd);
        ok = ok2 && ok;
    }
    {
        /* Two tiers: apply sets the whole group, match reads it
           back, a micro-adjustment (incl. the old balanced rows)
           reads custom. */
        RxSettings t;
        rx_settings_default(&t);
        int ok2 = rx_tier_match(&t) == 1 && t.perf_tier == 1;
        rx_tier_apply(&t, 0);
        ok2 = ok2 && rx_tier_match(&t) == 0 && !strcmp(t.filter, "crt") &&
              !strcmp(t.load_accel, "boot") && t.crt_scan == 60;
        rx_tier_apply(&t, 1);
        ok2 = ok2 && rx_tier_match(&t) == 1 &&
              !strcmp(t.filter, "original") &&
              !strcmp(t.load_accel, "auto");
        t.crt_scan = 60; /* CRT params ignored while CRT is off */
        ok2 = ok2 && rx_tier_match(&t) == 1;
        /* Old balanced group (CRT light + boot) is now custom,
           rows untouched. */
        rx_copy(t.filter, sizeof t.filter, "crt");
        t.crt_scan = 30; t.crt_curve = 0;
        t.crt_mask = t.crt_glow = t.crt_vignette = 0;
        rx_copy(t.load_accel, sizeof t.load_accel, "boot");
        ok2 = ok2 && rx_tier_match(&t) == 2 && t.crt_scan == 30;
        rx_copy(t.filter, sizeof t.filter, "bilinear");
        ok2 = ok2 && rx_tier_match(&t) == 2;
        printf("%s self-test perf tiers high/efficiency/custom (two tiers)\n",
               ok2 ? "PASS" : "FAIL");
        ok = ok2 && ok;
    }
    {
        /* Mount window: predicted letters + IPC status parsing. */
        char letters[5];
        rx_predict_letters(0, letters);
        int ok2 = !memcmp(letters, "ABCD?", 5);
        rx_predict_letters(1, letters);
        ok2 = ok2 && !memcmp(letters, "BCAD?", 5);
        char line[] = "ok\tboot\thdd1\tfd1\t-\tfd2\tGAME\\X\\Disk 2.dim"
                      "\thdd1\tGAME\\X\\game.hdf\thdd2\t-\tcd\t-";
        char boot[16];
        static char paths[5][RX_PATH];
        long show = -1;
        ok2 = ok2 &&
              rx_parse_ipc_status(line, boot, sizeof boot, paths, &show, NULL) &&
              !strcmp(boot, "hdd1") && !strcmp(paths[0], "-") &&
              !strcmp(paths[1], "GAME\\X\\Disk 2.dim") &&
              !strcmp(paths[2], "GAME\\X\\game.hdf") && show == 0;
        char line2[] = "ok\tboot\tfd1\tfd1\ta.dim\tfd2\t-\thdd1\t-"
                       "\thdd2\t-\tcd\t-\tshow\t3";
        ok2 = ok2 &&
              rx_parse_ipc_status(line2, boot, sizeof boot, paths, &show, NULL) &&
              show == 3;
        char line3[] = "ok\tboot\thdd1\tfd1\t-\tfd2\t-"
                       "\thdd1\tsaves\\MMDSP\\hdd1-from-hdi.hdf\thdd2\t-"
                       "\tcd\t-\tshow\t2\tpaused\t1";
        int paused = 0;
        ok2 = ok2 &&
              rx_parse_ipc_status(line3, boot, sizeof boot, paths, &show,
                                  &paused) &&
              show == 2 && paused == 1 &&
              strstr(paths[2], "hdd1-from-hdi.hdf") != NULL;
        char line4[] = "ok\tboot\tfd1\tfd1\tGAME\\X\\Disk1.dim"
                       "\tfd2\tGAME\\X\\Disk2.dim\thdd1\t-\thdd2\t-"
                       "\tcd\t-\tshow\t1\tpaused\t0"
                       "\tfd1idx\t0\tfd1total\t3"
                       "\tfd1next\tGAME\\X\\Disk2.dim"
                       "\tfd2idx\t1\tfd2total\t3"
                       "\tfd2next\tGAME\\X\\Disk3.dim"
                       "\tswap\t7\tswapdrive\t1"
                       "\tswapreason\tinsert disk 3\tautopaused\t1";
        RxIpcStatus st;
        ok2 = ok2 && rx_parse_ipc_status_ex(line4, &st) &&
              st.fd_idx[0] == 0 && st.fd_total[0] == 3 &&
              strstr(st.fd_next[0], "Disk2.dim") != NULL &&
              st.fd_idx[1] == 1 && st.fd_total[1] == 3 &&
              strstr(st.fd_next[1], "Disk3.dim") != NULL &&
              st.swap == 7 && st.swap_drive == 1 &&
              !strcmp(st.swap_reason, "insert disk 3") &&
              st.auto_paused == 1 && st.paused == 0;
        char line5[] = "ok\tboot\tfd1\tfd1\t-\tfd2\t-\thdd1\t-"
                       "\thdd2\t-\tcd\t-\tshow\t0\tpaused\t0"
                       "\tfd1idx\t-1\tfd1total\t2\tfd1next\tDisk1.dim"
                       "\tfd2idx\t-1\tfd2total\t2\tfd2next\t-"
                       "\tswap\t0\tswapdrive\t-1\tswapreason\t-"
                       "\tautopaused\t0";
        ok2 = ok2 && rx_parse_ipc_status_ex(line5, &st) &&
              st.fd_idx[0] == -1 && st.fd_idx[1] == -1 &&
              !strcmp(st.fd_next[1], "-") && st.swap_drive == -1;
        /* Natural disk order: Disk2 < Disk10, case-insensitive. */
        ok2 = ok2 && rx_natural_cmp("Disk2.dim", "Disk10.dim") < 0 &&
              rx_natural_cmp("disk10.dim", "DISK2.dim") > 0 &&
              rx_natural_cmp("Disk1.dim", "Disk2.dim") < 0 &&
              rx_natural_cmp("A2B9", "a2b10") < 0;
        char bad[] = "err auth";
        ok2 = ok2 && !rx_parse_ipc_status(bad, boot, sizeof boot, paths,
                                          &show, NULL);
        printf("%s self-test mount letters + ipc status parse (incl. fd idx/next/swap) + natural sort\n",
               ok2 ? "PASS" : "FAIL");
        ok = ok2 && ok;
    }
    {
        /* F2 mount definitions: ini_set preservation and HDI
           extract/writeback. */
        int ok2 = 1;
        const char *fx = "/tmp/retrox68k-mount-selftest";
        char path[RX_PATH], ini[RX_PATH];
        rx_mkdir_p(fx);
        snprintf(ini, sizeof ini, "%s/Info.ini", fx);
        FILE *f = rx_fopen(ini, "wb");
        fputs("; keep me\nTitle=Test\nHdd1=old.hdf\nHdd1=dup.hdf\n", f);
        fclose(f);
        ok2 = ok2 && rx_ini_set(ini, "Hdd1", "C:\\Games\\boot.hdi");
        ok2 = ok2 && rx_ini_set(ini, "Hdd2", "D:\\boot2.hdf");
        ok2 = ok2 && rx_ini_set(ini, "Hdd2", NULL);
        char v[RX_PATH];
        ok2 = ok2 && rx_ini_get(ini, "Title", v, sizeof v) &&
              !strcmp(v, "Test");
        ok2 = ok2 && rx_ini_get(ini, "Hdd1", v, sizeof v) &&
              strstr(v, "boot.hdi") != NULL;
        /* HDI fixture: 4096 header + payload. */
        char hdi[RX_PATH];
        snprintf(hdi, sizeof hdi, "%s/boot.hdi", fx);
        f = rx_fopen(hdi, "wb");
        for (int i = 0; i < 4096; i++) fputc(0xA5, f);
        for (int i = 0; i < 131072; i++) fputc(i & 0xFF, f);
        fclose(f);
        static RxGame g;
        memset(&g, 0, sizeof g);
        rx_copy(g.code, sizeof g.code, "MMDSP");
        rx_copy(g.hdd_explicit[0], RX_PATH, hdi);
        char report[4096] = "";
        ok2 = ok2 && rx_hdi_prepare(fx, &g, report, sizeof report);
        ok2 = ok2 && g.hdd_present[0] &&
              strstr(g.hdds[0], "hdd1-from-hdi.hdf") != NULL;
        /* Guest writes cache, exit syncs back into the HDI payload. */
        f = rx_fopen(g.hdds[0], "r+b");
        fseek(f, 100, SEEK_SET);
        fputc(0x5A, f);
        fclose(f);
        int changed = 0;
        report[0] = 0;
        ok2 = ok2 && rx_hdi_writeback_after(fx, &g, report,
                                            sizeof report, &changed) &&
              changed == 1;
        f = rx_fopen(hdi, "rb");
        fseek(f, 4096 + 100, SEEK_SET);
        ok2 = ok2 && fgetc(f) == 0x5A;
        fclose(f);
        printf("%s self-test F2 mount definitions (ini/HDI)\n  %s",
               ok2 ? "PASS" : "FAIL", report);
        ok = ok2 && ok;
        (void)path;
    }
    {
        /* Menu UX + F3: language cycle, ini round-trip of
           Language/LastGame/LastScroll, status
           (no media -> not ready engine -> not ready MT-32 ->
           playable), year/company built-in + Info override, save. */
        int ok2 = !strcmp(rx_language_next("zh-TW"), "en") &&
                  !strcmp(rx_language_next("en"), "ja") &&
                  !strcmp(rx_language_next("ja"), "zh-TW");
        const char *fx = "/tmp/retrox68k-ux-selftest";
        char path[RX_PATH];
        /* Idempotent reruns: drop last run's fake engine/BIOS first. */
        const char *stale[] = {"engines\\neetan.exe",
                               "engines\\roms\\x68k\\a.bin",
                               "engines\\roms\\x68k\\b.bin",
                               "engines\\roms\\x68k\\c.bin"};
        for (int i = 0; i < 4; i++) {
            snprintf(path, sizeof path, "%s\\%s", fx, stale[i]);
            rx_remove_file(path);
        }
        snprintf(path, sizeof path, "%s\\GAME\\DRACULA_X68K", fx);
        rx_mkdir_p(path);
        snprintf(path, sizeof path, "%s\\GAME\\GAROU_SP_X68K", fx);
        rx_mkdir_p(path);
        snprintf(path, sizeof path, "%s\\Info", fx);
        rx_mkdir_p(path);
        snprintf(path, sizeof path, "%s\\saves\\GAROU_SP_X68K", fx);
        rx_mkdir_p(path);
        snprintf(path, sizeof path, "%s\\GAME\\GAROU_SP_X68K\\game.hdf", fx);
        FILE *f = rx_fopen(path, "wb");
        if (f) { fputc('x', f); fclose(f); }
        snprintf(path, sizeof path, "%s\\saves\\GAROU_SP_X68K\\save.dat", fx);
        f = rx_fopen(path, "wb");
        if (f) { fputc('x', f); fclose(f); }
        snprintf(path, sizeof path, "%s\\Info\\GAROU_SP_X68K.ini", fx);
        f = rx_fopen(path, "wb");
        if (f) { fprintf(f, "Title=Garou\nYear=1994\nCompany=Magical\n");
                 fclose(f); }
        RxSettings fs;
        rx_settings_default(&fs);
        rx_copy(fs.language, sizeof fs.language, "ja");
        rx_copy(fs.last_game, sizeof fs.last_game, "GAROU_SP_X68K");
        fs.last_scroll = 3;
        ok2 = ok2 && rx_settings_save(fx, &fs);
        RxSettings fs2;
        rx_settings_load(fx, &fs2);
        ok2 = ok2 && !strcmp(fs2.language, "ja") &&
              !strcmp(fs2.last_game, "GAROU_SP_X68K") &&
              fs2.last_scroll == 3;
        static RxGame fg[8];
        int fn = rx_scan_games(fx, &fs2, fg, 8);
        const RxGame *drac = NULL, *garou = NULL;
        for (int i = 0; i < fn; i++) {
            if (rx_ieq(fg[i].code, "DRACULA_X68K")) drac = &fg[i];
            if (rx_ieq(fg[i].code, "GAROU_SP_X68K")) garou = &fg[i];
        }
        ok2 = ok2 && drac && garou &&
              drac->status == RX_ST_NO_MEDIA &&
              !strcmp(drac->year, "1988") &&
              !strcmp(drac->company, "Konami") &&
              garou->status == RX_ST_NOT_READY &&
              garou->status_reason == RX_SR_ENGINE &&
              !strcmp(garou->company, "Magical") && garou->has_save;
        /* Engine + BIOS sizes present: mt32 mode still not ready,
           external mode becomes playable. */
        snprintf(path, sizeof path, "%s\\engines\\roms\\x68k", fx);
        rx_mkdir_p(path);
        struct { const char *rel; long size; } roms[] = {
            {"engines\\neetan.exe", 4},
            {"engines\\roms\\x68k\\a.bin", 786432},
            {"engines\\roms\\x68k\\b.bin", 65536},
            {"engines\\roms\\x68k\\c.bin", 65536},
        };
        for (int i = 0; i < 4; i++) {
            snprintf(path, sizeof path, "%s\\%s", fx, roms[i].rel);
            f = rx_fopen(path, "wb");
            if (f) { fseek(f, roms[i].size - 1, SEEK_SET); fputc('x', f);
                     fclose(f); }
        }
        rx_copy(fs2.midi_mode, sizeof fs2.midi_mode, "mt32");
        fn = rx_scan_games(fx, &fs2, fg, 8);
        garou = NULL;
        for (int i = 0; i < fn; i++)
            if (rx_ieq(fg[i].code, "GAROU_SP_X68K")) garou = &fg[i];
        ok2 = ok2 && garou && garou->status == RX_ST_NOT_READY &&
              garou->status_reason == RX_SR_MT32;
        rx_copy(fs2.midi_mode, sizeof fs2.midi_mode, "external");
        fn = rx_scan_games(fx, &fs2, fg, 8);
        garou = NULL;
        for (int i = 0; i < fn; i++)
            if (rx_ieq(fg[i].code, "GAROU_SP_X68K")) garou = &fg[i];
        ok2 = ok2 && garou && garou->status == RX_ST_PLAYABLE;
        printf("%s self-test UX F3 cycle + ini remember + status states\n",
               ok2 ? "PASS" : "FAIL");
        ok = ok2 && ok;
    }
    printf(ok ? "PASS self-test all\n" : "FAIL self-test all\n");
    return ok ? 0 : 1;
}
#else
/* ---------- Windows GUI ---------- */
static char g_root[RX_PATH];
static RxSettings g_set;
static RxGame g_games[RX_MAX_GAMES];
static int g_ngames = 0;
static HWND g_main, g_list, g_detail, g_status, g_cover;
static HWND g_btns[6];
static wchar_t g_notice[256]; /* one-line notice (e.g. F3 font note),
                                 shown in the footer until selection moves */
static void rx_refresh_detail(void);
static void rx_aux(void);   /* F1 import helper window (modeless) */
static void rx_help(void);  /* F4 help window */
static void rx_handle_drop(HDROP drop); /* WM_DROPFILES -> Aux\aux.py */
static void rx_settings_dialog(void);   /* F2 */
static void rx_cycle_language(void);    /* F3 */
static int g_direct_index = -1; /* no-UI direct launch: GAME subdir name arg */
static int g_mount_override = -1; /* --mount-window=1 / --no-mount-window=0 */
/* Mount child resident? Always (unless --no-mount-window disables
   the IPC and child entirely), so an engine swap prompt can pop it
   up mid-game. Visible at start only when it will not block play:
   --mount-window forces it, no-UI direct launch shows it, UI launch
   follows the F2 MountWindow checkbox; otherwise it starts
   minimized on the taskbar (never hidden where it cannot be found). */
static int rx_mount_window_on(void) { return g_mount_override != 0; }
static int rx_mount_window_visible(void) {
    if (g_mount_override >= 0) return g_mount_override;
    if (g_direct_index >= 0) return 1; /* direct launch shows it */
    return g_set.mount_window;
}
static int rx_mount_child_main(const char *port_file, DWORD engine_pid,
                               const char *title, const char *game_dir,
                               const char *machine, int visible);
static WNDPROC g_list_orig;

/* ---------- unified dark theme (RetroDOS palette) ---------- */
#define RX_BG      RGB(18, 20, 28)    /* #12141C */
#define RX_HEADER  RGB(28, 32, 44)    /* #1C202C */
#define RX_PANEL   RGB(24, 28, 38)    /* #181C26 */
#define RX_INSET   RGB(16, 18, 26)    /* #10121A */
#define RX_SEL     RGB(52, 44, 24)    /* selected row */
#define RX_GOLD    RGB(240, 200, 90)  /* #F0C85A */
#define RX_TEXT    RGB(235, 238, 245)
#define RX_BODY    RGB(220, 225, 235)
#define RX_MUTED   RGB(170, 180, 200)
#define RX_WARN    RGB(240, 170, 90)
#define RX_BORDER  RGB(62, 70, 90)
static HBRUSH g_br_bg, g_br_header, g_br_panel, g_br_inset, g_br_sel;
static HFONT g_font_title, g_font_head, g_font_list, g_font_num,
             g_font_sub, g_font_badge, g_font_detail, g_font_ui, g_font_btn,
             g_font_cover_title, g_font_f1, g_font_f2, g_font_f2_title,
             g_font_mw_title, g_font_mw_head, g_font_mw_slot,
             g_font_mw_path, g_font_mw_sub, g_font_mw_btn;
static RECT g_rc_list, g_rc_right, g_rc_cover, g_rc_gametitle;
static ULONG_PTR g_gdiplus_token = 0;

/* GDI+ flat API (system gdiplus.dll) for Info cover JPEGs. */
typedef struct GpImage GpImage;
typedef struct GpGraphics GpGraphics;
struct RxGdiplusStartupInput {
    UINT32 GdiplusVersion;
    void *DebugEventCallback;
    BOOL SuppressBackgroundThread;
    BOOL SuppressExternalCodecs;
};
__declspec(dllimport) int WINAPI GdiplusStartup(
    ULONG_PTR *, const struct RxGdiplusStartupInput *, void *);
__declspec(dllimport) void WINAPI GdiplusShutdown(ULONG_PTR);
__declspec(dllimport) int WINAPI GdipLoadImageFromFile(const WCHAR *, GpImage **);
__declspec(dllimport) int WINAPI GdipDisposeImage(GpImage *);
__declspec(dllimport) int WINAPI GdipGetImageWidth(GpImage *, UINT *);
__declspec(dllimport) int WINAPI GdipGetImageHeight(GpImage *, UINT *);
__declspec(dllimport) int WINAPI GdipCreateFromHDC(HDC, GpGraphics **);
__declspec(dllimport) int WINAPI GdipDeleteGraphics(GpGraphics *);
__declspec(dllimport) int WINAPI GdipSetInterpolationMode(GpGraphics *, int);
__declspec(dllimport) int WINAPI GdipDrawImageRectI(
    GpGraphics *, GpImage *, INT, INT, INT, INT);
static GpImage *g_cover_img = NULL;

/* UI language: zh-TW (default) / en / ja, F3 only (main header
   shows current -> next; F2 has no language row), ini Language=.
   Text switches immediately; the font family follows at next launch
   (JhengHei covers kana/kanji meanwhile, Yu Gothic UI for ja). */
static const wchar_t *rx_tr(const wchar_t *zh, const wchar_t *en,
                            const wchar_t *ja) {
    if (rx_ieq(g_set.language, "en")) return en;
    if (rx_ieq(g_set.language, "ja")) return ja;
    return zh;
}
/* Status badge label/colours (P0): the badge says it, so titles are
   never greyed out for the player to guess why. */
static const wchar_t *rx_status_label(const RxGame *g) {
    if (g->status == RX_ST_PLAYABLE)
        return rx_tr(L"可玩", L"Playable", L"プレイ可能");
    if (g->status == RX_ST_NO_MEDIA)
        return rx_tr(L"缺遊戲檔", L"No media", L"メディアなし");
    return rx_tr(L"還不能玩", L"Not ready", L"未準備");
}
static void rx_status_colors(const RxGame *g, COLORREF *bg, COLORREF *fg) {
    if (g->status == RX_ST_PLAYABLE) { *bg = RGB(28, 64, 40); *fg = RGB(140, 230, 160); }
    else if (g->status == RX_ST_NO_MEDIA) { *bg = RGB(74, 52, 20); *fg = RX_WARN; }
    else { *bg = RGB(70, 34, 34); *fg = RGB(240, 150, 140); }
}
/* Player-language MIDI label for the second line / detail. */
static const wchar_t *rx_midi_short(const RxGame *g) {
    const char *m = rx_effective_midi_mode(g, &g_set);
    if (rx_ieq(m, "mt32")) return L"MT-32";
    if (rx_ieq(m, "external")) return L"MIDI→SC-8850";
    return rx_tr(L"FM（無 MIDI）", L"FM (no MIDI)", L"FM（MIDIなし）");
}
/* F3 affordance shows the NEXT language by name (RetroDOS style). */
static const wchar_t *rx_cur_lang_label(void) {
    if (rx_ieq(g_set.language, "en")) return L"English";
    if (rx_ieq(g_set.language, "ja")) return L"日本語";
    return L"繁體中文";
}
static const wchar_t *rx_next_lang_label(void) {
    const char *n = rx_language_next(g_set.language);
    if (rx_ieq(n, "en")) return L"English";
    if (rx_ieq(n, "ja")) return L"日本語";
    return L"繁體中文";
}
static void rx_refresh_buttons(void) {
    const wchar_t *btns[6];
    btns[0] = rx_tr(L"啟動", L"Start", L"開始");
    btns[1] = rx_tr(L"F1 輔助", L"F1 Import", L"F1 取込");
    btns[2] = rx_tr(L"F2 設定", L"F2 Settings", L"F2 設定");
    btns[3] = rx_tr(L"F4 說明", L"F4 Help", L"F4 ヘルプ");
    btns[4] = rx_tr(L"F5 掃描", L"F5 Rescan", L"F5 再スキャン");
    btns[5] = rx_tr(L"指令預覽", L"Command", L"コマンド");
    for (int i = 0; i < 6; i++)
        if (g_btns[i]) SetWindowTextW(g_btns[i], btns[i]);
}
static HFONT rx_make_font(int px, int bold) {
    /* Match the RetroDOS menu look (Chang 2026-12-15): DOS renders
       msjh.ttc Regular, grayscale AA, no bold.  Non-UI faces +
       ANTIALIASED instead of ClearType on the dark background. */
    const wchar_t *face = rx_ieq(g_set.language, "ja")
                              ? L"Yu Gothic"
                              : rx_ieq(g_set.language, "en")
                                    ? L"Segoe UI"
                                    : L"Microsoft JhengHei";
    return CreateFontW(-px, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, 0, 0, 0,
                       DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, face);
}
static void rx_theme_init(void) {
    g_br_bg = CreateSolidBrush(RX_BG);
    g_br_header = CreateSolidBrush(RX_HEADER);
    g_br_panel = CreateSolidBrush(RX_PANEL);
    g_br_inset = CreateSolidBrush(RX_INSET);
    g_br_sel = CreateSolidBrush(RX_SEL);
    /* Font px below are screenshot-measured (Chang 2026-12-15):
       DOS brand glyph 24px / list 19-20 / sub+badge 12 / right
       title 25 / body 16-17 / footer 17 on screen; the old sizes
       rendered 32/29/15/24px because Windows scaled this menu
       125%. DPI awareness (rx_dpi_aware) removes the scale, and
       these px land on the DOS glyph heights. */
    g_font_title = rx_make_font(30, 0);        /* brand glyph ~24px */
    g_font_head = rx_make_font(15, 0);         /* DOS header 21 stb -> 17 */
    g_font_list = rx_make_font(20, 0);         /* DOS list 28 stb -> 22 */
    g_font_num = rx_make_font(14, 0);          /* [n] */
    g_font_sub = rx_make_font(13, 0);          /* DOS sub 18 stb -> 14 */
    g_font_badge = rx_make_font(13, 0);        /* DOS badge 18 stb -> 14 */
    g_font_detail = rx_make_font(15, 0);       /* DOS detail/desc -> 17/18 */
    g_font_ui = rx_make_font(14, 0);           /* DOS footer 20 stb -> 16 */
    g_font_btn = rx_make_font(13, 0);
    g_font_cover_title = rx_make_font(26, 0);  /* DOS right title 36 stb -> 29 */
    g_font_f1 = rx_make_font(14, 0);  /* F1/F2 smaller (Chang: F2 too big) */
    g_font_f2 = rx_make_font(13, 0);           /* DOS F2 row 19 stb -> 15 */
    g_font_f2_title = rx_make_font(20, 0);
    /* Mount second window: smaller than the menu (Chang 2026-12-15). */
    g_font_mw_title = rx_make_font(16, 0);
    g_font_mw_head = rx_make_font(12, 0);
    g_font_mw_slot = rx_make_font(13, 0);
    g_font_mw_path = rx_make_font(12, 0);
    g_font_mw_sub = rx_make_font(11, 0);
    g_font_mw_btn = rx_make_font(12, 0);
    struct RxGdiplusStartupInput in = {1, NULL, FALSE, FALSE};
    GdiplusStartup(&g_gdiplus_token, &in, NULL);
}
static void rx_fill(HDC dc, const RECT *r, HBRUSH br) { FillRect(dc, r, br); }
static void rx_frame(HDC dc, const RECT *r, COLORREF c) {
    HBRUSH br = CreateSolidBrush(c);
    FrameRect(dc, r, br);
    DeleteObject(br);
}
static void rx_draw_text(HDC dc, const wchar_t *t, RECT r, COLORREF c,
                         HFONT f, UINT fmt) {
    HGDIOBJ old = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c);
    DrawTextW(dc, t, -1, &r, fmt);
    SelectObject(dc, old);
}
/* Dark colours for child controls (list/edit/static/checkbox). */
static LRESULT rx_ctlcolor(HDC dc, HWND ctl) {
    wchar_t cls[32];
    GetClassNameW(ctl, cls, 32);
    int inset = !wcscmp(cls, L"Edit") || !wcscmp(cls, L"ListBox");
    if (GetDlgCtrlID(ctl) >= 201 && GetDlgCtrlID(ctl) <= 203) {
        SetTextColor(dc, RX_GOLD); /* F2 group header 畫面/聲音/操作 */
        SetBkColor(dc, RX_BG);
        SetBkMode(dc, OPAQUE);
        return (LRESULT)g_br_bg;
    }
    if (ctl == g_status) { /* sits on the footer band */
        SetTextColor(dc, RX_MUTED);
        SetBkColor(dc, RX_HEADER);
        SetBkMode(dc, OPAQUE);
        return (LRESULT)g_br_header;
    }
    SetTextColor(dc, RX_BODY);
    SetBkColor(dc, inset ? RX_INSET : RX_BG);
    SetBkMode(dc, OPAQUE);
    return (LRESULT)(inset ? g_br_inset : g_br_bg);
}
/* Owner-drawn dark button, shared by main / F1 / F2. */
static void rx_draw_button_font(DRAWITEMSTRUCT *d, HFONT font) {
    wchar_t text[128];
    GetWindowTextW(d->hwndItem, text, 128);
    int pressed = (d->itemState & ODS_SELECTED) != 0;
    int focused = (d->itemState & ODS_FOCUS) != 0;
    rx_fill(d->hDC, &d->rcItem, pressed ? g_br_sel : g_br_panel);
    rx_frame(d->hDC, &d->rcItem, focused ? RX_GOLD : RX_BORDER);
    int disabled = (d->itemState & ODS_DISABLED) != 0;
    rx_draw_text(d->hDC, text, d->rcItem,
                 disabled ? RX_MUTED : focused ? RX_GOLD : RX_TEXT,
                 font, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}
static void rx_draw_button(DRAWITEMSTRUCT *d) {
    rx_draw_button_font(d, g_font_btn);
}

static void rx_wide(const char *u, wchar_t *w, size_t cap) {
    MultiByteToWideChar(CP_UTF8, 0, u, -1, w, (int)cap);
}
static void rx_from_wide(const wchar_t *w, char *u, size_t cap) {
    WideCharToMultiByte(CP_UTF8, 0, w, -1, u, (int)cap, NULL, NULL);
}
static int rx_sel(void) {
    if (g_direct_index >= 0) return g_direct_index;
    LRESULT i = SendMessageW(g_list, LB_GETCURSEL, 0, 0);
    return (i >= 0 && i < g_ngames) ? (int)i : -1;
}
/* P0: remember selection + scroll in RetroX68K.ini (LastGame= code,
   LastScroll= top index). Saved on selection change, launch, F3 and
   close, so reopening lands back on the same game. */
static void rx_remember_selection(int save) {
    int i = rx_sel();
    if (i >= 0) rx_copy(g_set.last_game, sizeof g_set.last_game,
                        g_games[i].code);
    if (g_list) {
        LRESULT top = SendMessageW(g_list, LB_GETTOPINDEX, 0, 0);
        if (top >= 0) g_set.last_scroll = (int)top;
    }
    if (save) rx_settings_save(g_root, &g_set);
}
/* F3: cycle zh-TW -> en -> ja, write Language= back immediately and
   repaint now. The font family is chosen at startup (rx_make_font),
   so it applies at next launch: the footer notice and F4
   both say so instead of pretending it switched. Language is
   main-header F3 only. Menu layer only: in-game F11 = guest XF1. */
static void rx_cycle_language(void) {
    rx_remember_selection(0);
    rx_copy(g_set.language, sizeof g_set.language,
            rx_language_next(g_set.language));
    rx_settings_save(g_root, &g_set);
    _snwprintf(g_notice, 256, L"%s",
        rx_tr(L"語言已切換為繁體中文並寫入 RetroX68K.ini；文字立即生效，字體下次啟動套用。",
              L"Language switched to English and saved to RetroX68K.ini; text applies now, the font at next launch.",
              L"言語を日本語に切り替えて RetroX68K.ini に保存しました。文字は即時、フォントは次回起動時に適用されます。"));
    rx_refresh_buttons();
    rx_refresh_detail();
    if (g_main) InvalidateRect(g_main, NULL, TRUE);
    if (g_list) InvalidateRect(g_list, NULL, TRUE);
    if (g_cover) InvalidateRect(g_cover, NULL, TRUE);
}
/* Left list / right cover+title+detail, header 64, footer 48
   (same geometry family as the 1280x800 RetroDOS menu). */
static void rx_layout(int w, int h) {
    /* RetroDOS v1.65 geometry (1280x800): header 66, search/list
       panel x24 w560, rows from y142 pitch 60, right panel x608
       w648, cover 640,106 584x300, title y420, detail y464,
       footer y758 h42. Smaller windows shrink the right/detail
       area first; font sizes stay DOS-effective, never scaled up. */
    int list_w = 544;
    if (w < 1280) list_w = w * 42 / 100;
    if (list_w < 340) list_w = 340;
    int list_bottom = h - 58;
    if (list_bottom < 342) list_bottom = 342;
    SetRect(&g_rc_list, 32, 142, 32 + list_w, list_bottom);
    int right_x = g_rc_list.right + 32;
    if (right_x > w - 360) right_x = w - 360;
    SetRect(&g_rc_right, right_x, 82, w - 24, h - 50);
    int cover_w = g_rc_right.right - g_rc_right.left - 64;
    if (cover_w < 200) cover_w = 200;
    int cover_h = 300;
    if (h < 800) cover_h = (h - 500) > 140 ? h - 500 : 140;
    SetRect(&g_rc_cover, g_rc_right.left + 32, 106,
            g_rc_right.left + 32 + cover_w, 106 + cover_h);
    SetRect(&g_rc_gametitle, g_rc_right.left + 32,
            g_rc_cover.bottom + 14, g_rc_right.right - 32,
            g_rc_cover.bottom + 56);
    if (g_list)
        MoveWindow(g_list, g_rc_list.left, g_rc_list.top,
                   g_rc_list.right - g_rc_list.left,
                   g_rc_list.bottom - g_rc_list.top, TRUE);
    if (g_cover)
        MoveWindow(g_cover, g_rc_cover.left, g_rc_cover.top,
                   g_rc_cover.right - g_rc_cover.left,
                   g_rc_cover.bottom - g_rc_cover.top, TRUE);
    if (g_detail)
        MoveWindow(g_detail, g_rc_right.left + 32,
                   g_rc_gametitle.bottom + 2,
                   g_rc_right.right - g_rc_right.left - 64,
                   g_rc_right.bottom - g_rc_gametitle.bottom - 10, TRUE);
    if (g_status)
        MoveWindow(g_status, 28, h - 34, w - 28 - 6 * 104 - 16, 24, TRUE);
    const int ids[] = {101, 102, 103, 107, 104, 105};
    for (int i = 0; i < 6; i++) {
        HWND b = g_main ? GetDlgItem(g_main, ids[i]) : NULL;
        if (b) MoveWindow(b, w - 24 - (6 - i) * 104 + 8, h - 36, 96, 30, TRUE);
    }
}
/* Load Info\<CODE>.jpg (fallback Info\default.jpg, as RetroDOS). */
static void rx_cover_reload(void) {
    if (g_cover_img) { GdipDisposeImage(g_cover_img); g_cover_img = NULL; }
    int i = rx_sel();
    if (i >= 0 && g_gdiplus_token) {
        char path[RX_PATH];
        rx_copy(path, sizeof path, g_games[i].cover);
        if (!rx_file_exists(path)) {
            char info[RX_PATH];
            rx_join(info, sizeof info, g_root, "Info");
            rx_join(path, sizeof path, info, "default.jpg");
        }
        if (rx_file_exists(path)) {
            wchar_t wpath[RX_PATH];
            rx_wide(path, wpath, RX_PATH);
            if (GdipLoadImageFromFile(wpath, &g_cover_img) != 0)
                g_cover_img = NULL;
        }
    }
    if (g_cover) InvalidateRect(g_cover, NULL, TRUE);
}
static LRESULT CALLBACK rx_cover_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_DROPFILES) { rx_handle_drop((HDROP)wp); return 0; }
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        rx_fill(dc, &rc, g_br_inset);
        if (g_cover_img) {
            UINT iw = 0, ih = 0;
            GdipGetImageWidth(g_cover_img, &iw);
            GdipGetImageHeight(g_cover_img, &ih);
            if (iw && ih) {
                int aw = rc.right - 16, ah = rc.bottom - 16;
                int dw = aw, dh = (int)((long long)aw * ih / iw);
                if (dh > ah) { dh = ah; dw = (int)((long long)ah * iw / ih); }
                GpGraphics *gr = NULL;
                if (GdipCreateFromHDC(dc, &gr) == 0 && gr) {
                    GdipSetInterpolationMode(gr, 7); /* high-quality bicubic */
                    GdipDrawImageRectI(gr, g_cover_img,
                                       (rc.right - dw) / 2,
                                       (rc.bottom - dh) / 2, dw, dh);
                    GdipDeleteGraphics(gr);
                }
            }
        } else {
            RECT t = rc;
            t.top = rc.bottom / 2 - 44;
            rx_draw_text(dc, rx_tr(L"尚無封面", L"No cover", L"カバーなし"), t, RX_MUTED, g_font_cover_title,
                         DT_CENTER | DT_SINGLELINE);
        }
        rx_frame(dc, &rc, RX_BORDER);
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
/* Main window background: header, panels, selected title, footer. */
static void rx_paint_main(HWND h) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    rx_fill(dc, &rc, g_br_bg);
    RECT header = {0, 0, rc.right, 66};
    rx_fill(dc, &header, g_br_header);
    RECT footer = {0, rc.bottom - 42, rc.right, rc.bottom};
    rx_fill(dc, &footer, g_br_header);
    rx_draw_text(dc, L"RetroX68K EMU", (RECT){28, 8, 300, 50}, RX_GOLD,
                 g_font_title, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    rx_draw_text(dc,
                 rx_tr(L"neetan fork · 感謝 neetandev",
                       L"neetan fork · thanks to neetandev",
                       L"neetan fork · neetandev に感謝"),
                 (RECT){268, 24, 570, 50}, RX_MUTED, g_font_sub,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    wchar_t right[160];
    /* Language lives here (top-right告知) + F3; F2 has no language
       row (Chang 2026-12-15: no duplication). Shows current -> next. */
    _snwprintf(right, 160, L"%d %s　F1 %s　F2 %s　F4 %s　%s · F3→%s", g_ngames,
               rx_tr(L"款", L"games", L"本"),
               rx_tr(L"輔助", L"Import", L"取込"),
               rx_tr(L"設定", L"Settings", L"設定"),
               rx_tr(L"說明", L"Help", L"ヘルプ"),
               rx_cur_lang_label(), rx_next_lang_label());
    rx_draw_text(dc, right, (RECT){rc.right - 700, 20, rc.right - 28, 50},
                 RX_MUTED, g_font_head,
                 DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    /* DOS panels: search/list column x24 w560, right x608 w648. */
    RECT search = {24, 82, g_rc_list.right + 8, 124};
    rx_fill(dc, &search, g_br_panel);
    rx_frame(dc, &search, RX_BORDER);
    rx_draw_text(dc,
        rx_tr(L"遊戲清單：↑↓ 選擇，Enter 啟動（F2 預掛 FD/HDD）",
              L"Games: Up/Down select, Enter start (F2 pre-mounts FD/HDD)",
              L"ゲーム：↑↓選択、Enter開始（F2でFD/HDD事前マウント）"),
        (RECT){42, 91, search.right - 16, 117}, RX_MUTED, g_font_sub,
        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    RECT lp = {24, 134, g_rc_list.right + 8, g_rc_list.bottom + 8};
    rx_fill(dc, &lp, g_br_panel);
    rx_frame(dc, &lp, RX_BORDER);
    RECT rp = g_rc_right;
    rx_fill(dc, &rp, g_br_panel);
    rx_frame(dc, &rp, RX_BORDER);
    int i = rx_sel();
    if (i >= 0) {
        wchar_t title[256];
        rx_wide(g_games[i].title, title, 256);
        rx_draw_text(dc, title, g_rc_gametitle, RX_GOLD,
                     g_font_cover_title,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    EndPaint(h, &ps);
}
/* Owner-drawn list row: [n] + title (never greyed out; the status
   badge at the right says 可玩/缺遊戲檔/還不能玩), second line in player
   language: year · company · MIDI mode · has-save. Mount counts moved
   to the detail small print (P1). */
static void rx_draw_list_item(DRAWITEMSTRUCT *d) {
    if ((int)d->itemID < 0 || (int)d->itemID >= g_ngames) return;
    RxGame *g = &g_games[d->itemID];
    int sel = (d->itemState & ODS_SELECTED) != 0;
    rx_fill(d->hDC, &d->rcItem, sel ? g_br_sel : g_br_inset);
    if (sel) rx_frame(d->hDC, &d->rcItem, RX_GOLD);
    wchar_t num[16];
    _snwprintf(num, 16, L"[%d]", (int)d->itemID + 1);
    RECT nr = {d->rcItem.left + 6, d->rcItem.top + 4,
               d->rcItem.left + 46, d->rcItem.top + 34};
    rx_draw_text(d->hDC, num, nr, RX_GOLD, g_font_num,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    /* Status badge pill, right-aligned on the title line. */
    const wchar_t *badge = rx_status_label(g);
    COLORREF badge_bg, badge_fg;
    rx_status_colors(g, &badge_bg, &badge_fg);
    SIZE bs = {0, 0};
    {
        HGDIOBJ old = SelectObject(d->hDC, g_font_badge);
        GetTextExtentPoint32W(d->hDC, badge, (int)wcslen(badge), &bs);
        SelectObject(d->hDC, old);
    }
    RECT br = {d->rcItem.right - 8 - (bs.cx + 22), d->rcItem.top + 4,
               d->rcItem.right - 8, d->rcItem.top + 30};
    {
        HBRUSH fill = CreateSolidBrush(badge_bg);
        rx_fill(d->hDC, &br, fill);
        DeleteObject(fill);
    }
    rx_frame(d->hDC, &br, badge_fg);
    rx_draw_text(d->hDC, badge, br, badge_fg, g_font_badge,
                 DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    wchar_t title[256];
    rx_wide(g->title, title, 256);
    RECT tr = {d->rcItem.left + 54, d->rcItem.top + 2,
               br.left - 10, d->rcItem.top + 34};
    rx_draw_text(d->hDC, title, tr, RX_TEXT, g_font_list,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    /* Second line: 年 · 公司 · MIDI模式 · 有存檔 (empty parts skipped). */
    wchar_t sub[256] = L"";
    wchar_t part[128];
    const char *parts8[2] = {g->year, g->company};
    for (int k = 0; k < 2; k++) {
        if (!parts8[k][0]) continue;
        rx_wide(parts8[k], part, 128);
        if (sub[0]) wcscat(sub, L" · ");
        wcscat(sub, part);
    }
    if (sub[0]) wcscat(sub, L" · ");
    wcscat(sub, rx_midi_short(g));
    if (g->has_save) {
        wcscat(sub, L" · ");
        wcscat(sub, rx_tr(L"有存檔", L"Save data", L"セーブあり"));
    }
    RECT sr = {d->rcItem.left + 54, d->rcItem.top + 34,
               d->rcItem.right - 12, d->rcItem.bottom - 2};
    rx_draw_text(d->hDC, sub, sr, RX_MUTED, g_font_sub,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}
/* Built-in short intros (Info Description=/DescriptionEn=/DescriptionJa=
   overrides). Detail is a game intro, not an engineering dump: media,
   sound, controls, load acceleration in plain words. The full launch
   command stays behind the preview button. */
static const wchar_t *rx_builtin_desc(const RxGame *g) {
    const char *code = rx_canonical_code(g->code);
    if (rx_ieq(code, "DRACULA_X68K"))
        return rx_tr(L"惡魔城（1988，Konami）：兩片磁碟同時掛載。音源選單選 3 走 SC-8850、選 2 走內建 MT-32（自備 ROM）、選 1 是 FM。選完後黑畫面載入一至兩分鐘是原版正常，載入加速會自動快進。",
                     L"Castlevania (1988, Konami): both disks mount together. Sound menu: 3 = SC-8850, 2 = built-in MT-32 (your ROMs), 1 = FM. A 1-2 minute black loading screen is original; load acceleration warps through it.",
                     L"悪魔城ドラキュラ（1988、Konami）：2枚同時マウント。音源メニュー 3=SC-8850、2=内蔵MT-32（ROM自備）、1=FM。選択後の1〜2分の黒画面は原版仕様で、ロード加速が早送りします。");
    if (rx_ieq(code, "ABURNER2_X68K"))
        return rx_tr(L"After Burner II（1989）：滑鼠類比操作，啟動自動捕捉滑鼠、左鍵射擊，右Ctrl+M 釋放。也可用 Xbox 左搖桿或飛行搖桿，扳機射擊。FM 音樂，無 MIDI。",
                     L"After Burner II (1989): analog mouse control, auto-captured at launch, left button fires, Right Ctrl+M releases. Xbox left stick or a flight stick also flies it, trigger fires. FM music, no MIDI.",
                     L"アフターバーナーII（1989）：マウスアナログ操作、起動時に自動キャプチャ、左ボタン射撃、右Ctrl+Mで解放。Xbox左スティックやフライトスティックでも操縦でき、トリガーで射撃。FM音楽、MIDIなし。");
    if (rx_ieq(code, "BUBBLE_BOBBLE_X68K"))
        return rx_tr(L"泡泡龍（1990）：雙人同時遊玩，第二支手把是 2P。FM 音樂，無 MIDI。隱藏模式按住 OPT.1 輸入 sybubblun。",
                     L"Bubble Bobble (1990): two players at once, second pad is 2P. FM music, no MIDI. Hidden mode: hold OPT.1 and type sybubblun.",
                     L"バブルボブル（1990）：2人同時プレイ、2つ目のパッドが2P。FM音楽、MIDIなし。隠しモードはOPT.1を押しながら sybubblun と入力。");
    if (rx_ieq(code, "GAROU_SP_X68K"))
        return rx_tr(L"餓狼傳說 Special（1994）：遊戲內音源選 SC-55，音樂送 SC-8850；FM 與語音並存是原版樣貌。MD 6 鍵手把，雙人對戰用第二支手把。",
                     L"Fatal Fury Special (1994): pick SC-55 in game and music goes to the SC-8850; FM and voices alongside are original. MD 6-button pad, second pad for versus.",
                     L"餓狼伝説SPECIAL（1994）：ゲーム内でSC-55を選ぶと音楽がSC-8850へ。FMと音声が並ぶのは原版仕様。MD 6ボタンパッド、対戦は2つ目のパッドで。");
    if (rx_ieq(code, "SF2CE_X68K"))
        return rx_tr(L"快打旋風II' Champion Edition（1993）：遊戲內音源選 MIDI，音樂送 SC-8850。CAPCOM 6 鍵：拳 X/Y/RB、腳 A/B/RT；進遊戲後在選項把搖桿模式選 CPSF-MD。標題淡入很暗，先等十秒。",
                     L"Street Fighter II' Champion Edition (1993): pick MIDI in game and music goes to the SC-8850. CAPCOM 6 buttons: punches X/Y/RB, kicks A/B/RT; set the pad mode to CPSF-MD in options. The title fade is dark - wait ten seconds.",
                     L"ストリートファイターII' チャンピオンエディション（1993）：ゲーム内でMIDIを選ぶと音楽がSC-8850へ。CAPCOM 6ボタン：パンチ X/Y/RB、キック A/B/RT。オプションでパッドモードをCPSF-MDに。タイトルは暗くフェードインするので10秒待ってください。");
    return rx_tr(L"X68000 遊戲。把自備映像放進遊戲目錄，Enter 開始；操作說明在 F4。",
                 L"An X68000 game. Put your own image in the game folder and press Enter; controls are in F4.",
                 L"X68000のゲーム。自分のイメージをゲームフォルダに入れてEnterで開始。操作はF4へ。");
}
static const wchar_t *rx_accel_label(const char *mode) {
    if (rx_ieq(mode, "auto"))
        return rx_tr(L"自動 Warp（黑畫面/載入快進，開機最快）", L"Auto warp (black/loading, fastest boot)",
                     L"自動ワープ（黒画面）");
    if (rx_ieq(mode, "boot"))
        return rx_tr(L"開機加速（到標題/選擇停止）",
                     L"Boot accel (stops at title/choice)",
                     L"起動加速（タイトル/選択で停止）");
    if (rx_ieq(mode, "manual"))
        return rx_tr(L"Tab 手動（按住 Tab 快進）", L"Manual (hold Tab)",
                     L"手動（Tab長押し）");
    return rx_tr(L"關", L"Off", L"オフ");
}
static void rx_refresh_detail(void) {
    static wchar_t buf[8192];
    int i = rx_sel();
    if (i < 0) {
        _snwprintf(buf, 8192, L"%s",
            rx_tr(L"還沒有遊戲。把舊目錄、zip 或磁碟檔拖進這個視窗，就會自動匯入；也可以按 F1 看輔助說明。\r\n本程式不含 ROM 或遊戲，全部請自備；引擎是 neetan fork，感謝 neetandev。",
                  L"No games yet. Drag an old folder, a zip, or disk files into this window to import them, or press F1 for the import helper.\r\nNo ROMs or games are included; bring your own. The engine is a neetan fork, thanks to neetandev.",
                  L"まだゲームがありません。旧フォルダ、zip、ディスクファイルをこのウィンドウにドラッグすると取り込めます。F1で取込ヘルプも見られます。\r\nROM・ゲームは含まれません。すべて自備です。エンジンはneetan forkです。neetandevに感謝。"));
    } else {
        RxGame *g = &g_games[i];
        const char *desc8 = rx_ieq(g_set.language, "en") && g->desc_en[0]
                                ? g->desc_en
                                : rx_ieq(g_set.language, "ja") && g->desc_ja[0]
                                      ? g->desc_ja
                                      : g->desc;
        wchar_t desc[1024];
        if (desc8[0]) rx_wide(desc8, desc, 1024);
        else _snwprintf(desc, 1024, L"%s", rx_builtin_desc(g));
        const char *midi = rx_effective_midi_mode(g, &g_set);
        wchar_t sound[256];
        if (rx_ieq(midi, "mt32"))
            _snwprintf(sound, 256, L"%s",
                rx_tr(L"內建 MT-32（ROM 自備）", L"Built-in MT-32 (your ROMs)",
                      L"内蔵MT-32（ROM自備）"));
        else if (rx_ieq(midi, "external")) {
            wchar_t dev[128];
            rx_wide(g->midi_device[0] ? g->midi_device : g_set.midi_device,
                    dev, 128);
            _snwprintf(sound, 256,
                rx_tr(L"外部 MIDI → SC-8850（裝置 %s）",
                      L"External MIDI to SC-8850 (device %s)",
                      L"外部MIDI → SC-8850（デバイス %s）"), dev);
        } else
            _snwprintf(sound, 256, L"%s",
                rx_tr(L"內建 FM（無 MIDI）", L"Built-in FM (no MIDI)",
                      L"内蔵FM（MIDIなし）"));
        /* Special controls only; the general key map lives in F4. */
        wchar_t controls[512];
        _snwprintf(controls, 512, L"%s",
            rx_mouse_capture_on(g)
                ? rx_tr(L"滑鼠類比（自動捕捉、左鍵射擊）；Xbox 左搖桿／飛行搖桿也可，扳機射擊，釋放方式見 F4",
                        L"Analog mouse (auto-capture, left button fires); Xbox left stick / flight stick also work, trigger fires; release in F4",
                        L"マウスアナログ（自動キャプチャ、左ボタン射撃）。Xbox左スティック／フライトスティックも可、トリガーで射撃。解放はF4へ")
                : rx_ieq(g->joypad, "capcom6")
                      ? rx_tr(L"CAPCOM 6 鍵（拳 X/Y/RB、腳 A/B/RT）；遊戲選項搖桿模式選 CPSF-MD",
                              L"CAPCOM 6 (punches X/Y/RB, kicks A/B/RT); set pad mode CPSF-MD in options",
                              L"CAPCOM 6（パンチ X/Y/RB、キック A/B/RT）。オプションでパッドモードをCPSF-MDに")
                      : rx_ieq(g->joypad, "md6")
                            ? rx_tr(L"MD 6 鍵手把；雙人對戰用第二支手把",
                                    L"MD 6-button pad; second pad for versus",
                                    L"MD 6ボタンパッド。対戦は2つ目のパッドで")
                            : rx_tr(L"手把／方向鍵+Z/X（一般操作見 F4）",
                                    L"Pad / arrows+Z/X (general keys in F4)",
                                    L"パッド／方向キー+Z/X（一般操作はF4へ）"));
        /* Line 1: can it start, and if not, the exact next step. */
        wchar_t start_line[640], wcode[128];
        rx_wide(g->code, wcode, 128);
        if (g->status == RX_ST_PLAYABLE)
            _snwprintf(start_line, 640, L"%s",
                rx_tr(L"可玩 — 按 Enter 開始",
                      L"Playable - press Enter to start",
                      L"プレイ可能 — Enterで開始"));
        else if (g->status == RX_ST_NO_MEDIA)
            _snwprintf(start_line, 640,
                rx_tr(L"缺遊戲檔 — 把舊目錄、zip 或磁碟檔拖進視窗匯入，或把映像放進 GAME\\%s\\ 後按 F5",
                      L"No media - drag an old folder, zip or disk file into the window, or put your image in GAME\\%s\\ and press F5",
                      L"メディアなし — 旧フォルダ、zip、ディスクファイルをドラッグするか、イメージを GAME\\%s\\ に入れてF5"),
                wcode);
        else if (g->status_reason == RX_SR_ENGINE)
            _snwprintf(start_line, 640, L"%s",
                rx_tr(L"還不能玩 — 請把 engines\\neetan.exe 放回 engines\\ 資料夾，再按 F5",
                      L"Not ready - put engines\\neetan.exe back in the engines\\ folder, then press F5",
                      L"未準備 — engines\\neetan.exe を engines\\ フォルダに戻してF5"));
        else if (g->status_reason == RX_SR_BIOS)
            _snwprintf(start_line, 640, L"%s",
                rx_tr(L"還不能玩 — 請把自備 BIOS 放進 engines\\roms\\x68k\\ 後按 F5（按 Enter 會列出缺哪些 ROM）",
                      L"Not ready - put your BIOS in engines\\roms\\x68k\\ and press F5 (Enter lists the missing ROMs)",
                      L"未準備 — BIOSを engines\\roms\\x68k\\ に入れてF5（Enterで不足ROMを表示）"));
        else if (g->status_reason == RX_SR_MT32)
            _snwprintf(start_line, 640, L"%s",
                rx_tr(L"還不能玩 — 請把自備 MT-32 ROM 放進 engines\\roms\\mt32\\ 後按 F5，或在 F2 把 MIDI 模式改回 external",
                      L"Not ready - put your MT-32 ROMs in engines\\roms\\mt32\\ and press F5, or set MIDI mode back to external in F2",
                      L"未準備 — MT-32 ROMを engines\\roms\\mt32\\ に入れてF5、またはF2でMIDIモードをexternalに戻す"));
        else
            _snwprintf(start_line, 640,
                rx_tr(L"還不能玩 — 請把缺少的遊戲檔補進 GAME\\%s\\ 後按 F5（按 Enter 會列出缺哪些檔）",
                      L"Not ready - add the missing media file to GAME\\%s\\ and press F5 (Enter lists what is missing)",
                      L"未準備 — 不足メディアを GAME\\%s\\ に補ってF5（Enterで不足ファイルを表示）"),
                wcode);
        /* Player language only: playable, music, disks
           pre-mounted, controls. No engineering small print. */
        wchar_t disks_line[256];
        if (g->ndisk >= 2)
            _snwprintf(disks_line, 256,
                rx_tr(L"FD %d 片，兩片預掛；需要換片時小窗自動跳出",
                      L"%d floppies, two pre-mounted; swap window pops up when needed",
                      L"FD %d枚、2枚事前マウント。交換時は小窓が自動表示"),
                g->ndisk);
        else if (g->ndisk == 1)
            _snwprintf(disks_line, 256, L"%s",
                rx_tr(L"FD 一片預掛", L"One floppy pre-mounted",
                      L"FD 1枚事前マウント"));
        else if (g->nhdd > 0)
            _snwprintf(disks_line, 256, L"%s",
                rx_tr(L"硬碟開機", L"Boots from hard disk",
                      L"ハードディスク起動"));
        else
            _snwprintf(disks_line, 256, L"%s",
                rx_tr(L"尚無媒體", L"No media yet", L"メディアなし"));
        _snwprintf(buf, 8192,
                   L"%s\r\n%s：%s\r\n%s：%s\r\n%s：%s\r\n\r\n%s",
                   start_line,
                   rx_tr(L"音樂", L"Music", L"音楽"), sound,
                   rx_tr(L"磁碟", L"Disks", L"ディスク"), disks_line,
                   rx_tr(L"操作", L"Controls", L"操作"), controls,
                   desc);
    }
    SetWindowTextW(g_detail, buf);
    rx_cover_reload();
    if (g_main) InvalidateRect(g_main, NULL, FALSE);
    wchar_t st[512];
    if (g_notice[0])
        _snwprintf(st, 512, L"%s", g_notice);
    else
        _snwprintf(st, 512,
               rx_tr(L"↑↓選擇　Enter啟動　F1輔助　F2設定　F3 %s　F4說明　F5重新掃描　Esc離開",
                     L"Up/Down  Enter start  F1 import  F2 settings  F3 %s  F4 help  F5 rescan  Esc quit",
                     L"↑↓選択　Enter開始　F1取込　F2設定　F3 %s　F4ヘルプ　F5再スキャン　Esc終了"),
               rx_next_lang_label());
    SetWindowTextW(g_status, st);
}
static void rx_rescan(void) {
    /* Keep the current selection across F5; on first scan this is the
       ini LastGame=/LastScroll= from the previous session (P0). */
    if (g_ngames > 0 && g_list) rx_remember_selection(0);
    g_notice[0] = 0;
    g_ngames = rx_scan_games(g_root, &g_set, g_games, RX_MAX_GAMES);
    SendMessageW(g_list, LB_RESETCONTENT, 0, 0);
    for (int i = 0; i < g_ngames; i++) {
        char line[512];
        wchar_t w[512];
        /* Chinese title first; the game code stays hidden in the menu. */
        snprintf(line, sizeof line, "%s", g_games[i].title);
        rx_wide(line, w, 512);
        SendMessageW(g_list, LB_ADDSTRING, 0, (LPARAM)w);
    }
    if (g_ngames) {
        int sel = 0;
        for (int i = 0; i < g_ngames; i++)
            if (g_set.last_game[0] &&
                rx_ieq(g_games[i].code, g_set.last_game)) { sel = i; break; }
        SendMessageW(g_list, LB_SETCURSEL, sel, 0);
        /* Restore scroll, clamped so the selected row stays visible. */
        int visible = (g_rc_list.bottom - g_rc_list.top) / 60;
        if (visible < 1) visible = 1;
        int top = g_set.last_scroll;
        if (top > sel) top = sel;
        if (top < sel - visible + 1) top = sel - visible + 1;
        if (top < 0) top = 0;
        SendMessageW(g_list, LB_SETTOPINDEX, top, 0);
    }
    rx_refresh_detail();
}

/* ---------- F1 aux import: drop old folder / zip / disk files ----------
   Dropping on the main window (or the aux window) runs Aux\aux.py
   with the dropped paths; aux.py copies recognised files into place
   (game disks, BIOS, MT-32 ROMs, Info, saves), never deletes the
   originals, skips duplicates and leaves conflicts untouched, then
   we rescan so imported games appear at once. Python is required,
   same as Aux\輔助-拖入舊目錄.bat; "python" is tried first, then the
   "py -3" launcher. The import runs in a visible console so copying
   progress is seen, and this window waits for it to finish. */
static int rx_run_aux_import(wchar_t *paths[], int npaths) {
    char aux8[RX_PATH], tmp[RX_PATH];
    rx_join(tmp, sizeof tmp, g_root, "Aux");
    rx_join(aux8, sizeof aux8, tmp, "aux.py");
    if (!rx_file_exists(aux8)) {
        MessageBoxW(g_main,
            rx_tr(L"找不到 Aux\\aux.py，無法匯入。請把 Aux 資料夾放回 RetroX68K 目錄。",
                  L"Aux\\aux.py is missing, so import cannot run. Put the Aux folder back next to RetroX68K.exe.",
                  L"Aux\\aux.py が見つからないため取り込めません。Auxフォルダを戻してください。"),
            L"RetroX68K", MB_ICONWARNING);
        return 0;
    }
    wchar_t waux[RX_PATH], wroot[RX_PATH];
    rx_wide(aux8, waux, RX_PATH);
    rx_wide(g_root, wroot, RX_PATH);
    static wchar_t cmd[32768];
    const wchar_t *launchers[2] = {L"python", L"py -3"};
    for (int t = 0; t < 2; t++) {
        int len = _snwprintf(cmd, 32768, L"%s \"%s\"", launchers[t], waux);
        if (len < 0) return 0;
        for (int i = 0; i < npaths; i++) {
            int add = _snwprintf(cmd + len, 32768 - len, L" \"%s\"", paths[i]);
            if (add < 0 || len + add >= 32768) return 0;
            len += add;
        }
        STARTUPINFOW si = {sizeof si};
        PROCESS_INFORMATION pi;
        /* CREATE_NEW_CONSOLE: aux.py prints what it copies; the player
           watches it work instead of staring at a frozen menu. */
        if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE,
                            CREATE_NEW_CONSOLE, NULL, wroot, &si, &pi))
            continue; /* launcher not found: try the next one */
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return code == 0;
    }
    MessageBoxW(g_main,
        rx_tr(L"找不到 Python，無法執行 Aux\\aux.py。請先安裝 Python，或自己把遊戲檔放進 GAME\\<代號>\\ 後按 F5 重新掃描。",
              L"Python was not found, so Aux\\aux.py cannot run. Install Python, or put the game files in GAME\\<CODE>\\ yourself and press F5 to rescan.",
              L"Pythonが見つからないため Aux\\aux.py を実行できません。Pythonを入れるか、ゲームファイルを GAME\\<CODE>\\ に入れてF5で再スキャンしてください。"),
        L"RetroX68K", MB_ICONWARNING);
    return 0;
}
static void rx_handle_drop(HDROP drop) {
    UINT n = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
    if (!n) { DragFinish(drop); return; }
    static wchar_t storage[64][RX_PATH];
    wchar_t *paths[64];
    int npaths = 0;
    for (UINT i = 0; i < n && npaths < 64; i++) {
        if (DragQueryFileW(drop, i, storage[npaths], RX_PATH))
            paths[npaths] = storage[npaths], npaths++;
    }
    DragFinish(drop);
    if (!npaths) return;
    if (g_status) {
        SetWindowTextW(g_status, rx_tr(L"匯入中…",
                                       L"Importing...",
                                       L"取り込み中…"));
        UpdateWindow(g_status);
    }
    int ok = rx_run_aux_import(paths, npaths);
    rx_rescan(); /* imported games show up right away */
    _snwprintf(g_notice, 256, L"%s", ok
        ? rx_tr(L"匯入完成，已重新掃描。紀錄在 Aux\\aux-log.txt。",
                L"Import done; list rescanned. Log: Aux\\aux-log.txt.",
                L"取り込み完了、再スキャンしました。記録は Aux\\aux-log.txt。")
        : rx_tr(L"匯入沒有完成，已重新掃描。紀錄在 Aux\\aux-log.txt。",
                L"Import did not finish; list rescanned. Log: Aux\\aux-log.txt.",
                L"取り込みは完了しませんでした。再スキャン済み。記録は Aux\\aux-log.txt。"));
    rx_refresh_detail();
    if (g_main) SetForegroundWindow(g_main);
    if (g_list) SetFocus(g_list);
}
/* Detail pane: accept drops too (it covers much of the main window),
   and let the F keys work when it has focus. */
static WNDPROC g_detail_orig;
static LRESULT CALLBACK rx_detail_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_DROPFILES) { rx_handle_drop((HDROP)wp); return 0; }
    if (m == WM_KEYDOWN) {
        switch (wp) {
        case VK_F1: rx_aux(); return 0;
        case VK_F2: rx_settings_dialog(); return 0;
        case VK_F3: rx_cycle_language(); return 0;
        case VK_F4: rx_help(); return 0;
        case VK_F5: rx_rescan(); return 0;
        case VK_ESCAPE: PostMessageW(g_main, WM_CLOSE, 0, 0); return 0;
        }
    }
    return CallWindowProcW(g_detail_orig, h, m, wp, lp);
}
/* Any game media detected? Placeholder GAME folders with no disk/HDF
   yet do not count: at startup that opens the F1 aux window. */
static int rx_any_game_media(void) {
    for (int i = 0; i < g_ngames; i++)
        if (g_games[i].status != RX_ST_NO_MEDIA) return 1;
    return 0;
}

static void rx_launch(void) {
    int i = rx_sel();
    if (i < 0) return;
    rx_remember_selection(1); /* reopening lands back on this game */
    RxGame *g = &g_games[i];
    char engine[RX_PATH], tmp[RX_PATH];
    rx_join(tmp, sizeof tmp, g_root, "engines");
    rx_join(engine, sizeof engine, tmp, "neetan.exe");
    if (!rx_file_exists(engine)) {
        MessageBoxW(g_main,
            L"找不到 engines\\neetan.exe。\n引擎由主線（neetan fork）建置後放入 engines\\，"
            L"啟動器本身不含引擎與任何遊戲資產。",
            L"RetroX68K", MB_ICONWARNING);
        return;
    }
    /* Explicit HDI images are prepared before launch. */
    if (rx_hdi_any(g)) {
        if (g_status) {
            SetWindowTextW(g_status, rx_tr(
                L"HDI 準備中…",
                L"Preparing HDI...",
                L"HDI準備中…"));
            UpdateWindow(g_status);
        }
        static char hd_report[8192];
        hd_report[0] = 0;
        if (!rx_hdi_prepare(g_root, g, hd_report, sizeof hd_report)) {
            static wchar_t wmsg[8192];
            rx_wide(hd_report, wmsg, 8192);
            MessageBoxW(g_main, wmsg, L"RetroX68K HDD",
                        MB_ICONWARNING);
            rx_refresh_detail();
            return;
        }
    }
    rx_refresh_hdds(g); /* any .hdf in the folder, whatever its name */
    if (!g->ndisk && !g->nhdd) {
        MessageBoxW(g_main,
            L"此遊戲目錄尚無可用媒體。請把自備軟碟映像"
            L"（.dim/.xdf/.hdm/.d88）或 .hdf 硬碟映像放進遊戲目錄後按 F5。",
            L"RetroX68K", MB_ICONWARNING);
        return;
    }
    {
        /* Explicit media that does not exist yet (placeholder folders):
           name the missing file instead of launching into an error. */
        static char missing_media[4096];
        missing_media[0] = 0;
        for (int j = 0; j < g->ndisk; j++)
            if (!rx_file_exists(g->disks[j])) {
                size_t n = strlen(missing_media);
                snprintf(missing_media + n, sizeof missing_media - n,
                         "缺少遊戲檔：%s\n", g->disks[j]);
            }
        for (int j = 0; j < RX_MAX_HDDS; j++)
            if (g->hdd_present[j] && !rx_file_exists(g->hdds[j])) {
                size_t n = strlen(missing_media);
                snprintf(missing_media + n, sizeof missing_media - n,
                         "缺少遊戲檔：%s\n", g->hdds[j]);
            }
        if (missing_media[0]) {
            size_t n = strlen(missing_media);
            snprintf(missing_media + n, sizeof missing_media - n,
                     "請把自備映像放進 GAME\\%s\\ 後按 F5。", g->code);
            static wchar_t wmsg[4096];
            rx_wide(missing_media, wmsg, 4096);
            MessageBoxW(g_main, wmsg, L"RetroX68K 缺遊戲檔", MB_ICONWARNING);
            return;
        }
    }
    {
        static char bios_report[4096];
        const char *machine = rx_effective_machine(g, &g_set);
        if (rx_bios_report(g_root, machine, bios_report, sizeof bios_report)) {
            static wchar_t wmsg[4096];
            rx_wide(bios_report, wmsg, 4096);
            MessageBoxW(g_main, wmsg, L"RetroX68K BIOS 缺檔", MB_ICONWARNING);
            return;
        }
    }
    if (rx_ieq(rx_effective_midi_mode(g, &g_set), "mt32")) {
        static char mt32_report[4096];
        if (rx_mt32_report(g_root, mt32_report, sizeof mt32_report)) {
            static wchar_t wmsg[4096];
            rx_wide(mt32_report, wmsg, 4096);
            MessageBoxW(g_main, wmsg, L"RetroX68K MT-32 ROM 缺檔",
                        MB_ICONWARNING);
            return;
        }
    }
    static char cmd[RX_COMMAND];
    rx_build_command(g_root, g, &g_set, cmd, sizeof cmd);
    /* Mount-info second window: the engine opens a localhost IPC
       channel only when asked (--ipc-port-file); a child copy of this
       launcher owns the window, so closing it never touches the game
       and the direct launcher can still exit. The token is generated
       by the engine and read back from the port file, never put on a
       command line. */
    char mount_port_file[RX_PATH] = "";
    if (rx_mount_window_on()) {
        wchar_t temp_w[RX_PATH];
        DWORD tn = GetTempPathW(RX_PATH, temp_w);
        char temp[RX_PATH];
        if (tn && tn < RX_PATH) rx_from_wide(temp_w, temp, sizeof temp);
        else rx_copy(temp, sizeof temp, ".");
        snprintf(mount_port_file, sizeof mount_port_file,
                 "%sretrox68k-mount-%lu-%lu.port", temp,
                 (unsigned long)GetCurrentProcessId(),
                 (unsigned long)GetTickCount());
        rx_remove_file(mount_port_file);
        {
            /* Launcher-known mount details for the child window, so
               it shows what was mounted even before IPC answers. */
            char info_file[RX_PATH];
            snprintf(info_file, sizeof info_file, "%s.mountinfo",
                     mount_port_file);
            FILE *mf = rx_fopen(info_file, "wb");
            if (mf) {
                fprintf(mf, "boot\t%s\n",
                        g->ndisk ? "fd1" : g->hdd_present[0] ? "hdd1"
                                                             : "none");
                const char *keys[4] = {"fd1", "fd2", "hdd1", "hdd2"};
                for (int slot = 0; slot < 4; slot++) {
                    char path[RX_PATH] = "-";
                    char detail[512] = "";
                    if (slot < 2 && slot < g->ndisk) {
                        rx_copy(path, sizeof path, g->disks[slot]);
                        snprintf(detail, sizeof detail,
                                 "floppy Disk %d/%d pre-mounted; "
                                 "mount window Next swaps",
                                 slot + 1, g->ndisk);
                    } else if (slot == 2 || slot == 3) {
                        int hs = slot - 2;
                        uint64_t sz = 0;
                        if (rx_hdi_slot_active(g, hs)) {
                            rx_copy(path, sizeof path,
                                    g->hdd_explicit[hs]);
                            rx_stat_path(path, &sz, NULL);
                            snprintf(detail, sizeof detail,
                                     "HDI %.1f MiB",
                                     (double)sz / 1048576.0);
                        } else if (g->hdd_present[hs]) {
                            rx_copy(path, sizeof path, g->hdds[hs]);
                            rx_stat_path(path, &sz, NULL);
                            snprintf(detail, sizeof detail,
                                     "HDF %.1f MiB",
                                     (double)sz / 1048576.0);
                        } else {
                            snprintf(detail, sizeof detail, "not mounted");
                        }
                    } else {
                        snprintf(detail, sizeof detail, "not mounted");
                    }
                    fprintf(mf, "%s\t%s\t%s\n", keys[slot], path, detail);
                }
                fclose(mf);
            }
        }
        size_t n = strlen(cmd);
        snprintf(cmd + n, sizeof cmd - n, " --ipc-port-file");
        rx_append_quoted(cmd, sizeof cmd, mount_port_file);
    }
    static wchar_t wcmd[RX_COMMAND];
    wchar_t wdir[RX_PATH];
    rx_wide(cmd, wcmd, RX_COMMAND);
    rx_wide(g->dir, wdir, RX_PATH);
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    /* fix3: never show a console for the engine and let it take the
       foreground so keyboard input (Dracula sound-menu 1/2/3) reaches
       the game window instead of a black console window. */
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOW;
    if (!CreateProcessW(NULL, wcmd, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, wdir, &si, &pi)) {
        static wchar_t msg[RX_COMMAND + 512];
        _snwprintf(msg, RX_COMMAND + 512, L"啟動失敗（錯誤 %lu）。", GetLastError());
        MessageBoxW(g_main, msg, L"RetroX68K", MB_ICONERROR);
        return;
    }
    AllowSetForegroundWindow(pi.dwProcessId);
    CloseHandle(pi.hThread);
    if (mount_port_file[0]) {
        /* Spawn the mount-window child: self --mount-child <portfile>
           <engine pid> <title> <game dir> <machine>. */
        wchar_t exe_w[RX_PATH];
        GetModuleFileNameW(NULL, exe_w, RX_PATH);
        char exe[RX_PATH], child_cmd[RX_COMMAND], pid_text[32];
        rx_from_wide(exe_w, exe, sizeof exe);
        char title[256];
        rx_copy(title, sizeof title, g->title);
        for (char *q = title; *q; q++) if (*q == '"') *q = '\'';
        snprintf(pid_text, sizeof pid_text, "%lu",
                 (unsigned long)pi.dwProcessId);
        child_cmd[0] = 0;
        rx_append_quoted(child_cmd, sizeof child_cmd, exe);
        size_t n = strlen(child_cmd);
        snprintf(child_cmd + n, sizeof child_cmd - n, " --mount-child");
        rx_append_quoted(child_cmd, sizeof child_cmd, mount_port_file);
        rx_append_quoted(child_cmd, sizeof child_cmd, pid_text);
        rx_append_quoted(child_cmd, sizeof child_cmd, title);
        rx_append_quoted(child_cmd, sizeof child_cmd, g->dir);
        rx_append_quoted(child_cmd, sizeof child_cmd,
                         rx_engine_machine_name(
                             rx_effective_machine(g, &g_set)));
        n = strlen(child_cmd);
        snprintf(child_cmd + n, sizeof child_cmd - n, " %d",
                 rx_mount_window_visible() ? 1 : 0);
        static wchar_t wchild[RX_COMMAND];
        rx_wide(child_cmd, wchild, RX_COMMAND);
        STARTUPINFOW csi = {sizeof csi};
        PROCESS_INFORMATION cpi;
        if (CreateProcessW(NULL, wchild, NULL, NULL, FALSE,
                           CREATE_NO_WINDOW, NULL, NULL, &csi, &cpi)) {
            CloseHandle(cpi.hThread);
            CloseHandle(cpi.hProcess);
        }
        /* Child spawn failure leaves the game running without the
           second window; the engine IPC just never gets a client. */
    }
    {
        /* Once the game is running the menu hides; it comes back
           when the engine exits. Direct launch has no menu and
           exits right away, unless an HDI needs syncing back. */
        int hide_menu = g_main != NULL;
        if (hide_menu) {
            EnableWindow(g_main, FALSE);
            ShowWindow(g_main, SW_HIDE);
        }
        int hdi_writeback = rx_hdi_any(g);
        if (hide_menu || hdi_writeback) {
            /* Wait for the engine to exit, pumping messages so the
               launcher stays responsive. */
            for (;;) {
                DWORD wait = MsgWaitForMultipleObjects(
                    1, &pi.hProcess, FALSE, INFINITE, QS_ALLINPUT);
                if (wait == WAIT_OBJECT_0) break;
                MSG msg;
                while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
                    if (msg.message == WM_QUIT) continue;
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
            static char hd_report[8192];
            hd_report[0] = 0;
            int changed = 0;
            int wok = 1;
            if (hdi_writeback) {
                int hdi_changed = 0;
                if (!rx_hdi_writeback_after(g_root, g, hd_report,
                                            sizeof hd_report,
                                            &hdi_changed))
                    wok = 0;
                changed += hdi_changed;
            }
            /* Game over: bring the menu back before any report box,
               so the box never parents to a hidden window. */
            if (hide_menu) {
                EnableWindow(g_main, TRUE);
                ShowWindow(g_main, SW_SHOW);
                SetForegroundWindow(g_main);
                if (g_list) SetFocus(g_list);
            } else if (g_main) {
                EnableWindow(g_main, TRUE);
            }
            if (hdi_writeback && !wok) {
                static wchar_t wmsg[8192];
                rx_wide(hd_report, wmsg, 8192);
                MessageBoxW(g_main, wmsg, L"RetroX68K HDD",
                            wok ? MB_ICONINFORMATION : MB_ICONWARNING);
            }
            rx_refresh_detail();
        }
    }
    CloseHandle(pi.hProcess);
}
/* --- Mount window (child process, small-window redo 2026-12-15) ---
   Spawned by rx_launch as: RetroX68K.exe --mount-child <portfile>
   <engine pid> <title> <game dir> <machine> <visible 0|1>.
   ~480x260, fully opaque window docked bottom-right,
   topmost but never stealing keyboard focus when it pops up.
   Only FD1/FD2 rows (index/total, current + next filename, Next /
   Eject buttons), a one-line HDD note when an HDF is mounted
   (display only),
   and Pause/Restart/Stop. Every operation is a window button; no
   Ctrl keys to remember. Minimizing (explicit -- button, native
   minimize box, or close) sends resume-auto and stays resident on
   the taskbar; it pops back up (no-activate) when the engine IPC
   swap count or show count changes, highlighting the drive that
   needs the next disk. It dies only with the engine. */
#define RX_MW_W 480
#define RX_MW_H 236       /* no HDD line */
#define RX_MW_H_HDD 260   /* with the one-line HDD note */
static HWND g_mw;
static char g_mw_port_file[RX_PATH];
static char g_mw_token[128];
static int g_mw_port = 0;
static DWORD g_mw_engine_pid = 0;
static char g_mw_title[256];
static char g_mw_dir[RX_PATH];
static char g_mw_machine[64];
static char g_mw_boot[16] = "none";
static char g_mw_paths[5][RX_PATH];
static char g_mw_known_path[4][RX_PATH];   /* launcher-known display path */
static char g_mw_known_detail[4][512];
static char g_mw_known_boot[16] = "none";
static int g_mw_paused = 0;
static int g_mw_auto_paused = 0;
static int g_mw_fd_idx[2] = {-2, -2};      /* -1 empty, -2 unreported */
static int g_mw_fd_total[2] = {0, 0};
static char g_mw_fd_next[2][RX_PATH] = {"-", "-"};
static char g_mw_swap_reason[256] = "";
static long g_mw_swap_seen = -1;  /* last IPC swap count seen */
static long g_mw_show_seen = -1;  /* last IPC show count seen */
static int g_mw_highlight = -1;   /* drive needing a swap, 0/1 */
static int g_mw_highlight_idx = -2;
static int g_mw_connected = 0;
static int g_mw_wait_ticks = 0;
static int g_mw_stopping = 0;
static int g_mw_hdd_shown = -1;
static HWND g_mw_status, g_mw_hdd_line, g_mw_min_btn;
static HWND g_mw_pause_btn, g_mw_restart_btn, g_mw_stop_btn;
static HWND g_mw_slot_label[2], g_mw_path_ctl[2], g_mw_next_ctl[2];
static HWND g_mw_eject_btn[2], g_mw_next_btn[2];
static const char *const g_mw_slot_keys[2] = {"fd1", "fd2"};
static const wchar_t *const g_mw_slot_names[2] = {L"FD1", L"FD2"};

/* Read "<port> <token>" the engine wrote. Returns 1 when ready. */
static int rx_mw_read_port_file(void) {
    FILE *f = rx_fopen(g_mw_port_file, "rb");
    if (!f) return 0;
    char buf[256] = "";
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    int port = 0;
    char token[128] = "";
    if (sscanf(buf, "%d %127s", &port, token) != 2 || port <= 0 || !token[0])
        return 0;
    g_mw_port = port;
    rx_copy(g_mw_token, sizeof g_mw_token, token);
    return 1;
}
static int rx_mw_engine_alive(void) {
    if (!g_mw_engine_pid) return 1;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, g_mw_engine_pid);
    if (!h) return 0;
    DWORD wait = WaitForSingleObject(h, 0);
    CloseHandle(h);
    return wait == WAIT_TIMEOUT;
}
/* Precise IPC failure text. The old message read WSAGetLastError()
   AFTER closesocket() (which clears it, hence the useless "WSA 0")
   and blamed a package-version mismatch for every stage. Now the
   stage and the Winsock code are captured at the failure point:
   port-file / connect refused / connect timeout / auth rejected /
   auth EOF / status timeout / command EOF / engine exited are all
   different sentences, and none of them guesses at versions. */
static void rx_mw_fail(char *reply, size_t cap, const char *stage,
                       int wsa) {
    if (!reply || !cap) return;
    const char *what = stage;
    if (!rx_mw_engine_alive())
        what = "engine exited (引擎已結束)";
    else if (!strcmp(stage, "port-file"))
        what = "port file not ready yet (引擎尚未開啟掛載通道)";
    else if (!strcmp(stage, "connect") && wsa == WSAECONNREFUSED)
        what = "connect refused (引擎未接受連線)";
    else if (!strcmp(stage, "connect") && wsa == WSAETIMEDOUT)
        what = "connect timeout (連線逾時)";
    else if (!strcmp(stage, "auth-rejected"))
        what = "auth rejected (token 不符)";
    else if (!strcmp(stage, "auth-eof"))
        what = "auth EOF (引擎在驗證前關閉連線)";
    else if (!strcmp(stage, "auth-timeout"))
        what = "auth timeout (驗證逾時)";
    else if (!strcmp(stage, "status-timeout"))
        what = "status timeout (引擎忙碌未回狀態)";
    else if (!strcmp(stage, "command-timeout"))
        what = "command timeout (命令逾時)";
    else if (!strcmp(stage, "command-eof"))
        what = "command EOF (引擎在回覆前關閉連線)";
    snprintf(reply, cap,
             "IPC %s [stage=%s WSA %d port %d] - planned mounts below; "
             "game unaffected (以下為預定掛載，遊戲不受影響)",
             what, stage, wsa, g_mw_port);
}
/* One IPC request on a fresh connection: auth, then the command.
   Returns 1 and the reply line (no newline) on transport success;
   the reply itself may start with "err ". Status gets a short
   timeout (snapshot answer, must be immediate even in boot warp);
   commands get longer (session executes on its frame loop). */
static int rx_mw_ipc_once(const char *command, char *reply, size_t cap) {
    if (reply && cap) reply[0] = 0;
    if (!g_mw_port && !rx_mw_read_port_file()) {
        rx_mw_fail(reply, cap, "port-file", 0);
        return 0;
    }
    SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) {
        rx_mw_fail(reply, cap, "socket", WSAGetLastError());
        return 0;
    }
    int is_status = !strcmp(command, "status") || !strcmp(command, "ping");
    DWORD timeout_ms = is_status ? 2000 : 6000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout_ms,
               sizeof timeout_ms);
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout_ms,
               sizeof timeout_ms);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)g_mw_port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int ok = 0;
    const char *stage = "connect";
    int wsa = 0;
    char buf[8192];
    size_t used = 0;
    if (connect(sock, (struct sockaddr *)&addr, sizeof addr) != 0) {
        wsa = WSAGetLastError(); /* before closesocket clears it */
    } else {
        char auth[192];
        snprintf(auth, sizeof auth, "auth %s\n", g_mw_token);
        stage = "auth-send";
        if (send(sock, auth, (int)strlen(auth), 0) == SOCKET_ERROR) {
            wsa = WSAGetLastError();
        } else {
            stage = "auth-eof";
            int lines = 0;
            char cmd_line[RX_PATH + 64];
            snprintf(cmd_line, sizeof cmd_line, "%s\n", command);
            while (used < sizeof buf - 1) {
                int got = recv(sock, buf + used,
                               (int)(sizeof buf - 1 - used), 0);
                if (got == SOCKET_ERROR) {
                    wsa = WSAGetLastError();
                    if (wsa == WSAETIMEDOUT)
                        stage = lines == 0 ? "auth-timeout"
                                : is_status ? "status-timeout"
                                            : "command-timeout";
                    break;
                }
                if (got == 0) {
                    stage = lines == 0 ? "auth-eof" : "command-eof";
                    break;
                }
                used += (size_t)got;
                buf[used] = 0;
                char *nl = strchr(buf, '\n');
                if (!nl) continue;
                if (lines == 0) {
                    if (strncmp(buf, "ok auth", 7) != 0) {
                        stage = "auth-rejected";
                        break;
                    }
                    lines = 1;
                    stage = "command-eof";
                    size_t rest = used - (size_t)(nl + 1 - buf);
                    memmove(buf, nl + 1, rest);
                    used = rest;
                    buf[used] = 0;
                    if (send(sock, cmd_line, (int)strlen(cmd_line), 0) ==
                        SOCKET_ERROR) {
                        wsa = WSAGetLastError();
                        stage = "command-send";
                        break;
                    }
                    nl = strchr(buf, '\n');
                    if (!nl) continue;
                }
                *nl = 0;
                rx_copy(reply, cap, buf);
                ok = 1;
                break;
            }
        }
    }
    closesocket(sock);
    if (!ok) rx_mw_fail(reply, cap, stage, wsa);
    return ok;
}
/* IPC with one re-read/retry only when the port file changed (a
   restarted engine writes a new port/token). No same-port sleep
   retry: status is a snapshot and must not stall the window. */
static int rx_mw_ipc(const char *command, char *reply, size_t cap) {
    if (reply && cap) reply[0] = 0;
    if (rx_mw_ipc_once(command, reply, cap)) return 1;
    int old_port = g_mw_port;
    char old_token[128];
    rx_copy(old_token, sizeof old_token, g_mw_token);
    g_mw_port = 0;
    if (rx_mw_read_port_file() &&
        (g_mw_port != old_port || strcmp(g_mw_token, old_token) != 0))
        return rx_mw_ipc_once(command, reply, cap);
    return 0;
}
static void rx_mw_set_text(HWND ctl, const wchar_t *text) {
    wchar_t current[1024];
    GetWindowTextW(ctl, current, 1024);
    if (wcscmp(current, text)) SetWindowTextW(ctl, text);
}
static void rx_mw_read_mountinfo(void) {
    char info_file[RX_PATH];
    snprintf(info_file, sizeof info_file, "%s.mountinfo", g_mw_port_file);
    FILE *f = rx_fopen(info_file, "rb");
    if (!f) return;
    char line[2048];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *tab1 = strchr(line, '\t');
        if (!tab1) continue;
        *tab1 = 0;
        char *rest = tab1 + 1;
        if (!strcmp(line, "boot")) {
            rx_copy(g_mw_known_boot, sizeof g_mw_known_boot, rest);
            continue;
        }
        static const char *const keys4[4] = {"fd1", "fd2", "hdd1", "hdd2"};
        for (int i = 0; i < 4; i++) {
            if (strcmp(line, keys4[i])) continue;
            char *tab2 = strchr(rest, '\t');
            if (tab2) {
                *tab2 = 0;
                rx_copy(g_mw_known_detail[i], 512, tab2 + 1);
            }
            rx_copy(g_mw_known_path[i], RX_PATH, rest);
        }
    }
    fclose(f);
}
/* Fully opaque mount window (Chang, 2026-12-15): the layered
   semi-transparency faded in/out and flickered, so it is gone --
   no WS_EX_LAYERED, no alpha timer, no fade. */
/* Dock bottom-right of the work area (taskbar excluded), topmost.
   Showing never activates: SWP_NOACTIVATE + SW_SHOWNOACTIVATE, so
   the game's keyboard focus is untouched when it pops up. */
static void rx_mw_dock(int show) {
    if (!g_mw) return;
    if (show && IsIconic(g_mw)) ShowWindow(g_mw, SW_SHOWNOACTIVATE);
    RECT wa, rc;
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0))
        wa = (RECT){0, 0, GetSystemMetrics(SM_CXSCREEN),
                    GetSystemMetrics(SM_CYSCREEN)};
    GetWindowRect(g_mw, &rc);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    SetWindowPos(g_mw, HWND_TOPMOST, wa.right - w - 12,
                 wa.bottom - h - 12, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE |
                     (show ? SWP_SHOWWINDOW : 0));
}
static void rx_mw_pop_up(void) {
    rx_mw_dock(1);
    if (g_mw) InvalidateRect(g_mw, NULL, TRUE);
}
static void rx_mw_layout(void) {
    if (!g_mw) return;
    RECT rc;
    GetClientRect(g_mw, &rc);
    int cw = rc.right, ch = rc.bottom;
    if (g_mw_min_btn) MoveWindow(g_mw_min_btn, cw - 56, 4, 44, 26, TRUE);
    if (g_mw_status) MoveWindow(g_mw_status, 12, 36, cw - 24, 18, TRUE);
    for (int i = 0; i < 2; i++) {
        int y = 58 + i * 54;
        if (g_mw_slot_label[i])
            MoveWindow(g_mw_slot_label[i], 12, y, 124, 18, TRUE);
        if (g_mw_path_ctl[i])
            MoveWindow(g_mw_path_ctl[i], 140, y, cw - 152, 18, TRUE);
        if (g_mw_next_ctl[i])
            MoveWindow(g_mw_next_ctl[i], 12, y + 22, cw - 196, 18, TRUE);
        if (g_mw_next_btn[i])
            MoveWindow(g_mw_next_btn[i], cw - 176, y + 18, 80, 28, TRUE);
        if (g_mw_eject_btn[i])
            MoveWindow(g_mw_eject_btn[i], cw - 88, y + 18, 76, 28, TRUE);
    }
    if (g_mw_hdd_line)
        MoveWindow(g_mw_hdd_line, 12, ch - 60, cw - 24, 18, TRUE);
    if (g_mw_pause_btn)
        MoveWindow(g_mw_pause_btn, 12, ch - 36, 104, 28, TRUE);
    if (g_mw_restart_btn)
        MoveWindow(g_mw_restart_btn, 124, ch - 36, 104, 28, TRUE);
    if (g_mw_stop_btn)
        MoveWindow(g_mw_stop_btn, 236, ch - 36, 140, 28, TRUE);
}
/* The HDD note is one small line only when a SASI HDF is mounted;
   with none mounted the window is shorter and no row is reserved. */
static void rx_mw_apply_hdd_visibility(int needed) {
    if (!g_mw || needed == g_mw_hdd_shown) return;
    g_mw_hdd_shown = needed;
    if (g_mw_hdd_line)
        ShowWindow(g_mw_hdd_line, needed ? SW_SHOW : SW_HIDE);
    RECT rc;
    GetWindowRect(g_mw, &rc);
    int want_h = needed ? RX_MW_H_HDD : RX_MW_H;
    if (rc.bottom - rc.top != want_h)
        SetWindowPos(g_mw, NULL, 0, 0, RX_MW_W, want_h,
                     SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER);
    RECT wa;
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
        GetWindowRect(g_mw, &rc);
        if (!IsIconic(g_mw) &&
            (rc.bottom > wa.bottom || rc.right > wa.right))
            rx_mw_dock(0);
    }
    rx_mw_layout();
}
static void rx_mw_render(int live) {
    const char *boot = live ? g_mw_boot : g_mw_known_boot;
    int hdd_boot = !strcmp(boot, "hdd1");
    int known_boot = hdd_boot || !strcmp(boot, "fd1");
    char letters[5];
    rx_predict_letters(hdd_boot, letters);
    for (int i = 0; i < 2; i++) {
        const char *status_path = g_mw_paths[i];
        const char *known = g_mw_known_path[i];
        const char *display = "-";
        int mounted = 0;
        if (live && strcmp(status_path, "-") != 0) {
            mounted = 1;
            display = status_path;
        } else if (!live && known[0] && strcmp(known, "-") != 0) {
            mounted = 1;
            display = known;
        }
        wchar_t label[96];
        const wchar_t *mark = g_mw_highlight == i
            ? rx_tr(L"▶需換片 ", L">> SWAP ", L"▶交換 ") : L"";
        if (g_mw_fd_idx[i] >= 0 && g_mw_fd_total[i] > 0)
            _snwprintf(label, 96, L"%s%s [%c:] %d/%d", mark,
                       g_mw_slot_names[i],
                       known_boot ? letters[i] : '-',
                       g_mw_fd_idx[i] + 1, g_mw_fd_total[i]);
        else if (g_mw_fd_idx[i] == -1 && g_mw_fd_total[i] > 0)
            _snwprintf(label, 96, L"%s%s [%c:] —/%d", mark,
                       g_mw_slot_names[i],
                       known_boot ? letters[i] : '-',
                       g_mw_fd_total[i]);
        else
            _snwprintf(label, 96, L"%s%s [%c:]", mark,
                       g_mw_slot_names[i],
                       known_boot ? letters[i] : '-');
        rx_mw_set_text(g_mw_slot_label[i], label);
        wchar_t path_w[RX_PATH];
        if (mounted) rx_wide(rx_basename(display), path_w, RX_PATH);
        else _snwprintf(path_w, RX_PATH, L"%s",
                        rx_tr(L"（空槽）", L"(empty)", L"（空）"));
        rx_mw_set_text(g_mw_path_ctl[i], path_w);
        wchar_t next_w[RX_PATH + 32];
        if (live && strcmp(g_mw_fd_next[i], "-") != 0 &&
            g_mw_fd_next[i][0]) {
            wchar_t nw[RX_PATH];
            rx_wide(rx_basename(g_mw_fd_next[i]), nw, RX_PATH);
            _snwprintf(next_w, RX_PATH + 32, L"%s%s",
                       rx_tr(L"下一片：", L"Next: ", L"次："), nw);
        } else {
            _snwprintf(next_w, RX_PATH + 32, L"%s—",
                       rx_tr(L"下一片：", L"Next: ", L"次："));
        }
        rx_mw_set_text(g_mw_next_ctl[i], next_w);
        /* Next works whenever a list exists (total unreported on an
           old engine: let the engine decide). Eject needs a disk. */
        EnableWindow(g_mw_next_btn[i],
                     live && g_mw_fd_total[i] != 1 &&
                         !(g_mw_fd_total[i] == 0 && g_mw_fd_idx[i] != -2));
        EnableWindow(g_mw_eject_btn[i], live && mounted);
    }
    /* HDD: one small display-only line, only when mounted. */
    {
        wchar_t hdd_w[1024] = L"";
        int needed = 0;
        for (int slot = 0; slot < 2; slot++) {
            const char *live_path = g_mw_paths[2 + slot];
            const char *known = g_mw_known_path[2 + slot];
            const char *display = NULL;
            if (live && strcmp(live_path, "-") != 0)
                display = known[0] && strcmp(known, "-") != 0
                              ? known : live_path;
            else if (!live && known[0] && strcmp(known, "-") != 0)
                display = known;
            if (!display) continue;
            wchar_t nw[RX_PATH];
            rx_wide(rx_basename(display), nw, RX_PATH);
            size_t n = wcslen(hdd_w);
            _snwprintf(hdd_w + n, 1024 - n, L"%sHDD%d %s",
                       needed ? L" · " : L"", slot + 1, nw);
            needed = 1;
        }
        if (needed) {
            wchar_t full[1100];
            _snwprintf(full, 1100, L"%s%s",
                       rx_tr(L"HDD（只顯示）：", L"HDD (display only): ",
                             L"HDD（表示のみ）："), hdd_w);
            rx_mw_set_text(g_mw_hdd_line, full);
        }
        rx_mw_apply_hdd_visibility(needed);
    }
    if (g_mw_pause_btn) EnableWindow(g_mw_pause_btn, live);
    if (g_mw_restart_btn) EnableWindow(g_mw_restart_btn, live);
    if (g_mw_stop_btn && !g_mw_stopping)
        EnableWindow(g_mw_stop_btn, live);
    if (g_mw_pause_btn)
        rx_mw_set_text(g_mw_pause_btn,
            g_mw_auto_paused
                ? rx_tr(L"繼續（自動暫停）", L"Resume (auto-paused)",
                        L"再開（自動停止）")
                : g_mw_paused
                      ? rx_tr(L"繼續 Resume", L"Resume", L"再開 Resume")
                      : rx_tr(L"暫停 Pause", L"Pause",
                              L"一時停止 Pause"));
    if (g_mw)
        rx_mw_set_text(g_mw,
            g_mw_highlight >= 0
                ? (g_mw_highlight == 0
                       ? rx_tr(L"需換片 FD1 — 掛載", L"Swap FD1 - Mounts",
                               L"FD1交換 — マウント")
                       : rx_tr(L"需換片 FD2 — 掛載", L"Swap FD2 - Mounts",
                               L"FD2交換 — マウント"))
                : rx_tr(L"掛載 / Mounts / マウント",
                        L"Mounts / 掛載 / マウント",
                        L"マウント / 掛載 / Mounts"));
    if (g_mw) InvalidateRect(g_mw, NULL, FALSE);
}
static void rx_mw_refresh(void) {
    if (!g_mw_port && !rx_mw_read_port_file()) {
        g_mw_wait_ticks++;
        g_mw_connected = 0;
        rx_mw_render(0);
        rx_mw_set_text(g_mw_status,
            g_mw_wait_ticks > 30
                ? rx_tr(L"引擎尚未開啟掛載通道（預定掛載如下，遊戲不受影響）",
                        L"Engine mount channel not ready (planned mounts; game unaffected)",
                        L"エンジンのマウント通道未準備（予定マウント、ゲームに影響なし）")
                : rx_tr(L"連線中…（等待引擎開啟掛載通道）",
                        L"Connecting... (waiting for the engine mount channel)",
                        L"接続中…（エンジンのマウント通道待ち）"));
        return;
    }
    char reply[8192];
    if (!rx_mw_ipc("status", reply, sizeof reply)) {
        g_mw_connected = 0;
        rx_mw_render(0);
        wchar_t rw[1024];
        rx_wide(reply, rw, 1024);
        rx_mw_set_text(g_mw_status, rw); /* in-window only, no modal */
        return;
    }
    RxIpcStatus st;
    if (!rx_parse_ipc_status_ex(reply, &st)) return;
    int pop = 0;
    if (g_mw_show_seen < 0) g_mw_show_seen = st.show;
    else if (st.show != g_mw_show_seen) {
        g_mw_show_seen = st.show;
        pop = 1;
    }
    if (st.swap >= 0) {
        if (g_mw_swap_seen < 0) {
            g_mw_swap_seen = st.swap;
            /* Already auto-paused for a swap when we connected. */
            if (st.auto_paused && st.swap_drive >= 0 &&
                st.swap_drive < 2) {
                g_mw_highlight = st.swap_drive;
                g_mw_highlight_idx = st.fd_idx[st.swap_drive];
                pop = 1;
            }
        } else if (st.swap != g_mw_swap_seen) {
            g_mw_swap_seen = st.swap;
            g_mw_highlight = (st.swap_drive >= 0 && st.swap_drive < 2)
                                 ? st.swap_drive : -1;
            g_mw_highlight_idx = g_mw_highlight >= 0
                                     ? st.fd_idx[g_mw_highlight] : -2;
            pop = 1; /* auto swap prompt: pop up, no focus steal */
        }
    }
    /* The highlighted drive changed disks: swap is done. */
    if (g_mw_highlight >= 0 && g_mw_highlight_idx != -2 &&
        st.fd_idx[g_mw_highlight] != -2 &&
        st.fd_idx[g_mw_highlight] != g_mw_highlight_idx)
        g_mw_highlight = -1;
    g_mw_connected = 1;
    g_mw_paused = st.paused;
    g_mw_auto_paused = st.auto_paused;
    rx_copy(g_mw_boot, sizeof g_mw_boot, st.boot);
    for (int i = 0; i < 5; i++)
        rx_copy(g_mw_paths[i], RX_PATH, st.paths[i]);
    for (int i = 0; i < 2; i++) {
        g_mw_fd_idx[i] = st.fd_idx[i];
        g_mw_fd_total[i] = st.fd_total[i];
        rx_copy(g_mw_fd_next[i], RX_PATH, st.fd_next[i]);
    }
    rx_copy(g_mw_swap_reason, sizeof g_mw_swap_reason, st.swap_reason);
    wchar_t title_w[256], status[1024];
    rx_wide(g_mw_title, title_w, 256);
    if (g_mw_highlight >= 0) {
        wchar_t reason_w[256];
        rx_wide(strcmp(g_mw_swap_reason, "-") ? g_mw_swap_reason : "",
                reason_w, 256);
        _snwprintf(status, 1024, L"%s FD%d%s%s%s",
            rx_tr(L"需換片：按", L"Swap needed: press Next on",
                  L"交換が必要です："),
            g_mw_highlight + 1,
            rx_tr(L" 的「下一片」", L"", L" の「次」"),
            reason_w[0] ? L" · " : L"", reason_w);
    } else {
        wchar_t machine_w[64];
        rx_wide(g_mw_machine, machine_w, 64);
        _snwprintf(status, 1024, L"%s　%s：%s　%s%s%s",
            title_w,
            rx_tr(L"開機碟", L"Boot", L"起動"),
            !strcmp(st.boot, "hdd1") ? L"HDD1"
                : !strcmp(st.boot, "fd1") ? L"FD1" : L"?",
            machine_w,
            g_mw_auto_paused
                ? rx_tr(L"　【自動暫停】", L" [auto-paused]",
                        L"【自動停止】")
                : g_mw_paused
                      ? rx_tr(L"　【已暫停】", L" [paused]",
                              L"【一時停止】")
                      : L"",
            rx_tr(L"　「—」縮小到工作列", L"  -- minimizes to taskbar",
                  L"　「—」でタスクバーへ"));
    }
    rx_mw_set_text(g_mw_status, status);
    rx_mw_render(1);
    if (pop) rx_mw_pop_up();
}
/* Failures are quiet: status line only, never a modal box. */
static void rx_mw_show_error(const char *reply) {
    wchar_t w[1024];
    rx_wide(reply && reply[0] ? reply : "IPC unknown failure", w, 1024);
    if (strncmp(reply, "IPC ", 4) == 0) {
        g_mw_connected = 0;
        rx_mw_render(0);
    }
    if (g_mw_status) rx_mw_set_text(g_mw_status, w);
}
static void rx_mw_next(int slot) {
    char command[64], reply[8192];
    snprintf(command, sizeof command, "next %s", g_mw_slot_keys[slot]);
    if (!rx_mw_ipc(command, reply, sizeof reply))
        rx_mw_show_error(reply[0] ? reply : "IPC unknown failure");
    else if (strncmp(reply, "ok", 2) != 0)
        rx_mw_show_error(reply);
    else if (g_mw_highlight == slot)
        g_mw_highlight = -1;
    rx_mw_refresh();
}
static void rx_mw_eject(int slot) {
    char command[64], reply[8192];
    snprintf(command, sizeof command, "eject %s", g_mw_slot_keys[slot]);
    if (!rx_mw_ipc(command, reply, sizeof reply))
        rx_mw_show_error(reply[0] ? reply : "IPC unknown failure");
    else if (strncmp(reply, "ok", 2) != 0)
        rx_mw_show_error(reply);
    else if (g_mw_highlight == slot)
        g_mw_highlight = -1;
    rx_mw_refresh();
}
static void rx_mw_pause_toggle(void) {
    char reply[8192];
    const char *cmd = (g_mw_paused || g_mw_auto_paused) ? "resume"
                                                        : "pause";
    if (!rx_mw_ipc(cmd, reply, sizeof reply) ||
        strncmp(reply, "ok", 2) != 0)
        rx_mw_show_error(reply[0] ? reply : "IPC unknown failure");
    rx_mw_refresh();
}
/* Minimize only, never disappear: resident on the taskbar, click to
   bring back. Sends resume-auto so an auto-paused swap prompt does
   not leave the game frozen while the window is away. */
static void rx_mw_minimize(void) {
    if (!g_mw || IsIconic(g_mw)) return;
    ShowWindow(g_mw, SW_MINIMIZE);
    if (g_mw_connected) {
        char reply[8192];
        if (!rx_mw_ipc("resume-auto", reply, sizeof reply) ||
            strncmp(reply, "ok", 2) != 0)
            rx_mw_show_error(reply[0] ? reply
                                      : "IPC unknown failure");
    }
}
static void rx_mw_restart(void) {
    /* No confirm (Chang 2026-12-16): the button click is the intent. */
    char reply[8192];
    if (!rx_mw_ipc("restart", reply, sizeof reply) ||
        strncmp(reply, "ok", 2) != 0)
        rx_mw_show_error(reply[0] ? reply : "IPC unknown failure");
    rx_mw_refresh();
}
/* Stop: asks first, then IPC "stop" (same exit path as the engine's
   own quit, media flush on exit). Never TerminateProcess. */
static void rx_mw_stop(void) {
    if (g_mw_stopping) return;
    /* No confirm: stop button click is the intent. */
    char reply[8192];
    if (!rx_mw_ipc("stop", reply, sizeof reply) ||
        strncmp(reply, "ok", 2) != 0) {
        rx_mw_show_error(reply[0] ? reply : "IPC unknown failure");
        return;
    }
    g_mw_stopping = 1;
    EnableWindow(g_mw_stop_btn, FALSE);
    rx_mw_set_text(g_mw_stop_btn,
        rx_tr(L"停機中…", L"Stopping...", L"停止中…"));
    rx_mw_set_text(g_mw_status,
        rx_tr(L"停機中…引擎寫回媒體後結束，本視窗會自動關閉。",
              L"Stopping... the engine flushes media and exits; this window closes itself.",
              L"停止中…エンジンがメディアを書き戻して終了し、このウィンドウは自動で閉じます。"));
}
static LRESULT CALLBACK rx_mw_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        rx_fill(dc, &rc, g_br_bg);
        RECT header = {0, 0, rc.right, 34};
        rx_fill(dc, &header, g_br_header);
        wchar_t title_w[256], head[320];
        rx_wide(g_mw_title, title_w, 256);
        _snwprintf(head, 320, L"%s　%s",
                   rx_tr(L"掛載", L"Mounts", L"マウント"), title_w);
        rx_draw_text(dc, head, (RECT){12, 4, rc.right - 64, 30},
                     RX_GOLD, g_font_mw_title,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE |
                         DT_END_ELLIPSIS);
        if (g_mw_highlight >= 0) {
            int y = 58 + g_mw_highlight * 54;
            RECT row = {6, y - 5, rc.right - 6, y + 51};
            rx_frame(dc, &row, RX_GOLD);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        return rx_ctlcolor((HDC)wp, (HWND)lp);
    case WM_DRAWITEM:
        rx_draw_button_font((DRAWITEMSTRUCT *)lp, g_font_mw_btn);
        return TRUE;
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == 230) rx_mw_stop();
        else if (id == 231) rx_mw_pause_toggle();
        else if (id == 232) rx_mw_restart();
        else if (id == 233) rx_mw_minimize();
        else if (id >= 210 && id < 212) rx_mw_eject(id - 210);
        else if (id >= 240 && id < 242) rx_mw_next(id - 240);
        return 0;
    }
    case WM_TIMER:
        if (!rx_mw_engine_alive()) {
            DestroyWindow(h);
            return 0;
        }
        rx_mw_refresh();
        return 0;
    case WM_SIZE:
        rx_mw_layout();
        return 0;
    case WM_CLOSE:
        rx_mw_minimize(); /* close only minimizes, never disappears */
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_MINIMIZE ||
            (wp & 0xFFF0) == SC_CLOSE) {
            rx_mw_minimize();
            return 0;
        }
        break;
    case WM_DESTROY:
        KillTimer(h, 1);
        KillTimer(h, 2);
        {
            char info_file[RX_PATH];
            snprintf(info_file, sizeof info_file, "%s.mountinfo",
                     g_mw_port_file);
            rx_remove_file(info_file);
        }
        rx_remove_file(g_mw_port_file);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
static int rx_mount_child_main(const char *port_file, DWORD engine_pid,
                               const char *title, const char *game_dir,
                               const char *machine, int visible) {
    rx_copy(g_mw_port_file, sizeof g_mw_port_file, port_file);
    g_mw_engine_pid = engine_pid;
    rx_copy(g_mw_title, sizeof g_mw_title, title);
    rx_copy(g_mw_dir, sizeof g_mw_dir, game_dir);
    rx_copy(g_mw_machine, sizeof g_mw_machine, machine);
    for (int i = 0; i < 4; i++) {
        rx_copy(g_mw_paths[i], RX_PATH, "-");
        rx_copy(g_mw_known_path[i], RX_PATH, "-");
        g_mw_known_detail[i][0] = 0;
    }
    rx_copy(g_mw_paths[4], RX_PATH, "-");
    rx_mw_read_mountinfo();
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
    rx_theme_init();
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = rx_mw_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hbrBackground = g_br_bg;
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = L"RetroX68KMounts";
    RegisterClassW(&wc);
    int hdd_known = (g_mw_known_path[2][0] &&
                     strcmp(g_mw_known_path[2], "-") != 0) ||
                    (g_mw_known_path[3][0] &&
                     strcmp(g_mw_known_path[3], "-") != 0);
    int win_h = hdd_known ? RX_MW_H_HDD : RX_MW_H;
    RECT wa;
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0))
        wa = (RECT){0, 0, GetSystemMetrics(SM_CXSCREEN),
                    GetSystemMetrics(SM_CYSCREEN)};
    /* Opaque + topmost + taskbar resident.
       Native minimize box plus the explicit -- button in the header;
       no maximize, no resize. */
    g_mw = CreateWindowExW(WS_EX_TOPMOST |
                               WS_EX_APPWINDOW,
        L"RetroX68KMounts",
        rx_tr(L"掛載 / Mounts / マウント", L"Mounts / 掛載 / マウント",
              L"マウント / 掛載 / Mounts"),
        WS_OVERLAPPED | WS_CAPTION | WS_MINIMIZEBOX,
        wa.right - RX_MW_W - 12, wa.bottom - win_h - 12,
        RX_MW_W, win_h, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_mw) return 1;
    g_mw_min_btn = CreateWindowW(L"BUTTON", L"—",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        408, 4, 44, 26, g_mw, (HMENU)(LONG_PTR)233, NULL, NULL);
    g_mw_status = CreateWindowW(L"STATIC", L"",
        WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS,
        12, 36, 456, 18, g_mw, NULL, NULL, NULL);
    SendMessageW(g_mw_status, WM_SETFONT, (WPARAM)g_font_mw_head, TRUE);
    for (int i = 0; i < 2; i++) {
        int y = 58 + i * 54;
        g_mw_slot_label[i] = CreateWindowW(L"STATIC", g_mw_slot_names[i],
            WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS,
            12, y, 124, 18, g_mw, NULL, NULL, NULL);
        SendMessageW(g_mw_slot_label[i], WM_SETFONT,
                     (WPARAM)g_font_mw_slot, TRUE);
        g_mw_path_ctl[i] = CreateWindowW(L"STATIC", L"-",
            WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS,
            140, y, 312, 18, g_mw, NULL, NULL, NULL);
        SendMessageW(g_mw_path_ctl[i], WM_SETFONT,
                     (WPARAM)g_font_mw_path, TRUE);
        g_mw_next_ctl[i] = CreateWindowW(L"STATIC", L"",
            WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS,
            12, y + 22, 256, 18, g_mw, NULL, NULL, NULL);
        SendMessageW(g_mw_next_ctl[i], WM_SETFONT,
                     (WPARAM)g_font_mw_sub, TRUE);
        g_mw_next_btn[i] = CreateWindowW(L"BUTTON",
            rx_tr(L"下一片", L"Next", L"次へ"),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            284, y + 18, 80, 28, g_mw, (HMENU)(LONG_PTR)(240 + i),
            NULL, NULL);
        g_mw_eject_btn[i] = CreateWindowW(L"BUTTON",
            rx_tr(L"退片", L"Eject", L"イジェクト"),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            372, y + 18, 76, 28, g_mw, (HMENU)(LONG_PTR)(210 + i),
            NULL, NULL);
    }
    g_mw_hdd_line = CreateWindowW(L"STATIC", L"",
        WS_CHILD | SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS,
        12, 200, 456, 18, g_mw, NULL, NULL, NULL);
    SendMessageW(g_mw_hdd_line, WM_SETFONT, (WPARAM)g_font_mw_sub, TRUE);
    g_mw_pause_btn = CreateWindowW(L"BUTTON",
        rx_tr(L"暫停 Pause", L"Pause", L"一時停止 Pause"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        12, 224, 104, 28, g_mw, (HMENU)(LONG_PTR)231, NULL, NULL);
    g_mw_restart_btn = CreateWindowW(L"BUTTON",
        rx_tr(L"重啟 Restart", L"Restart", L"再起動 Restart"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        124, 224, 104, 28, g_mw, (HMENU)(LONG_PTR)232, NULL, NULL);
    g_mw_stop_btn = CreateWindowW(L"BUTTON",
        rx_tr(L"停機（結束）", L"Stop (exit)", L"停止（終了）"),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        236, 224, 140, 28, g_mw, (HMENU)(LONG_PTR)230, NULL, NULL);
    rx_mw_layout();
    /* Planned mounts first, before any IPC attempt. */
    rx_mw_render(0);
    if (visible) rx_mw_pop_up();
    else ShowWindow(g_mw, SW_SHOWMINNOACTIVE); /* taskbar resident */
    UpdateWindow(g_mw);
    rx_mw_refresh();
    SetTimer(g_mw, 1, 500, NULL);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    WSACleanup();
    return 0;
}

/* --- F4 help window (dark, synced with RetroDOS/RetroClab98) --- */
static HWND g_help, g_help_edit;
static LRESULT CALLBACK rx_child_key_proc(HWND h, UINT m, WPARAM wp,
                                          LPARAM lp) {
    WNDPROC orig = (WNDPROC)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (m == WM_KEYDOWN && (wp == VK_ESCAPE || wp == VK_F4)) {
        PostMessageW(GetParent(h), WM_CLOSE, 0, 0);
        return 0;
    }
    return CallWindowProcW(orig, h, m, wp, lp);
}
static void rx_subclass_keys(HWND ctl) {
    WNDPROC orig = (WNDPROC)SetWindowLongPtrW(
        ctl, GWLP_WNDPROC, (LONG_PTR)rx_child_key_proc);
    SetWindowLongPtrW(ctl, GWLP_USERDATA, (LONG_PTR)orig);
}

/* Cap a dialog to the work area (taskbar excluded) and centre it, so
   F1/F2/F4 never open taller than the screen (Chang 2026-12-15: F2 too
   big, confirm button off-screen). Returns window x/y/w/h. */
static void rx_fit_dialog(int want_w, int want_h, int *x, int *y,
                          int *w, int *h) {
    RECT wa;
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0))
        wa = (RECT){0, 0, GetSystemMetrics(SM_CXSCREEN),
                    GetSystemMetrics(SM_CYSCREEN)};
    int max_w = wa.right - wa.left - 16;
    int max_h = wa.bottom - wa.top - 16;
    *w = want_w < max_w ? want_w : max_w;
    *h = want_h < max_h ? want_h : max_h;
    *x = wa.left + (wa.right - wa.left - *w) / 2;
    *y = wa.top + (wa.bottom - wa.top - *h) / 2;
}
static const wchar_t *rx_help_text(void) {
    return rx_tr(
    L"RetroX68K EMU 是模擬器（以 neetan fork 為引擎的選單介面），不是 recomp。感謝 neetandev；不含 ROM 或遊戲，全部自備。\r\n\r\n"
    L"選單：↑↓ 選擇、Enter 啟動、F1 輔助、F2 設定、F3 語言、F4 說明、F5 重新掃描、Esc 離開。\r\n"
    L"匯入遊戲：把舊目錄、zip 或磁碟檔拖進主視窗即可，說明在 F1。\r\n"
    L"遊戲放 GAME\\<代號>\\（軟碟或 .hdf）；BIOS 放 engines\\roms\\x68k\\；MT-32 ROM 放 engines\\roms\\mt32\\。\r\n\r\n"
    L"操作：手把方向 + A/B（鍵盤方向鍵 + Z/X）；Alt+Enter 全螢幕。\r\n"
    L"換片：小窗／右邊條按「下一片」「退片」，「—」縮小；需換片時自動跳出（只顯示文字等按鍵的提示偵測不到，請點工作列叫回小窗）。\r\n\r\n"
    L"F2 第一列建議檔位：高畫質／高效率兩段（預設高效率，開機最快），切換整組套用，下方列可微調。\r\n"
    L"惡魔城音源：3 = SC-8850、2 = MT-32。\r\n"
    L"MIDI 與濾鏡在 F2 設定。",
    L"RetroX68K EMU is an emulator (neetan fork with a launcher UI), not a recomp. Thanks to neetandev; no ROMs or games included, bring your own.\r\n\r\n"
    L"Menu: Up/Down select, Enter start, F1 import, F2 settings, F3 language, F4 help, F5 rescan, Esc quit.\r\n"
    L"Import: drag an old folder, a zip, or disk files into the main window; details in F1.\r\n"
    L"Games go in GAME\\<CODE>\\ (floppies or .hdf); BIOS in engines\\roms\\x68k\\; MT-32 ROMs in engines\\roms\\mt32\\.\r\n\r\n"
    L"In game: pad direction + A/B (keyboard arrows + Z/X); Alt+Enter fullscreen.\r\n"
    L"Disk swap: Next / Eject in the small window or right side bar, -- minimizes; it pops up when a swap is needed (a text-only prompt cannot be detected - click the taskbar icon to bring the window back).\r\n\r\n"
    L"F2 first row is the recommended tier: High / Efficiency, two tiers (default Efficiency, fastest boot); picking one applies the whole group, rows below can be micro-adjusted.\r\n"
    L"Dracula sound menu: 3 = SC-8850, 2 = MT-32.\r\n"
    L"MIDI and filters are in F2.",
    L"RetroX68K EMU はエミュレータ（neetan fork の UI）で、recomp ではありません。neetandev に感謝。ROM・ゲームは含まれず、すべて自備です。\r\n\r\n"
    L"メニュー：↑↓選択、Enter開始、F1取込、F2設定、F3言語、F4ヘルプ、F5再スキャン、Esc終了。\r\n"
    L"取り込み：旧フォルダ、zip、ディスクファイルをメインウィンドウにドラッグ。詳しくはF1。\r\n"
    L"ゲームは GAME\\<CODE>\\（フロッピーまたは .hdf）、BIOSは engines\\roms\\x68k\\、MT-32 ROMは engines\\roms\\mt32\\ へ。\r\n\r\n"
    L"操作：パッド方向 + A/B（キーボードは方向キー + Z/X）。Alt+Enter全画面。\r\n"
    L"ディスク交換：小窓／右ベゼルの「次へ」「イジェクト」、「—」で最小化。交換が必要な時に自動表示（文字だけのプロンプトは検出できないので、タスクバーから小窓を呼び戻してください）。\r\n\r\n"
    L"F2の先頭行はおすすめ档位：高画質／高効率の2段（既定は高効率、起動最速）。選ぶと一括適用、下の行は微調整可。\r\n"
    L"悪魔城の音源：3 = SC-8850、2 = MT-32。\r\n"
    L"MIDIとフィルターはF2で設定。");
}
static LRESULT CALLBACK rx_help_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        rx_fill(dc, &rc, g_br_bg);
        RECT header = {0, 0, rc.right, 48};
        rx_fill(dc, &header, g_br_header);
        rx_draw_text(dc, rx_tr(L"RetroX68K EMU 說明（F4）", L"RetroX68K EMU Help (F4)", L"RetroX68K EMU ヘルプ（F4）"),
                     (RECT){24, 6, rc.right - 24, 42}, RX_GOLD,
                     g_font_f2_title, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        rx_draw_text(dc, rx_tr(L"按 Esc / F4 返回選單，↑↓ / 滾輪捲動", L"Esc / F4 back to menu, Up/Down / wheel scroll", L"Esc / F4でメニューへ、↑↓/ホイールスクロール"),
                     (RECT){24, rc.bottom - 36, rc.right - 24, rc.bottom - 6},
                     RX_MUTED, g_font_f2,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE:
        if (g_help_edit)
            MoveWindow(g_help_edit, 20, 56, LOWORD(lp) - 40,
                       HIWORD(lp) - 56 - 44, TRUE);
        return 0;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        return rx_ctlcolor((HDC)wp, (HWND)lp);
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE || wp == VK_F4) DestroyWindow(h);
        return 0;
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        EnableWindow(g_main, TRUE);
        SetForegroundWindow(g_main);
        SetFocus(g_list);
        g_help = NULL;
        g_help_edit = NULL;
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
static void rx_help(void) {
    if (g_help) { SetForegroundWindow(g_help); return; }
    static int registered = 0;
    if (!registered) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = rx_help_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hbrBackground = g_br_bg;
        wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
        wc.lpszClassName = L"RetroX68KHelp";
        RegisterClassW(&wc);
        registered = 1;
    }
    int fx, fy, fw, fh;
    rx_fit_dialog(920, 668, &fx, &fy, &fw, &fh); /* DOS F2 card 920x668 */
    g_help = CreateWindowExW(WS_EX_DLGMODALFRAME, L"RetroX68KHelp",
        rx_tr(L"RetroX68K EMU 說明（F4）", L"RetroX68K EMU Help (F4)", L"RetroX68K EMU ヘルプ（F4）"),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME,
        fx, fy, fw, fh, g_main, NULL,
        GetModuleHandleW(NULL), NULL);
    RECT crc;
    GetClientRect(g_help, &crc);
    g_help_edit = CreateWindowExW(0, L"EDIT", rx_help_text(),
        WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL,
        20, 56, crc.right - 40, crc.bottom - 100, g_help, NULL, NULL, NULL);
    SendMessageW(g_help_edit, WM_SETFONT, (WPARAM)g_font_f1, TRUE);
    SendMessageW(g_help_edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELPARAM(14, 14));
    rx_subclass_keys(g_help_edit);
    EnableWindow(g_main, FALSE);
    ShowWindow(g_help, SW_SHOW);
    SetFocus(g_help_edit);
}

/* --- F1 aux window: drag-and-drop import helper ---
   Modeless on purpose: the main window stays usable while this is
   open, so the player can drag files straight into the main window
   (dropping them on this window works too). */
static HWND g_aux, g_aux_edit;
static LRESULT CALLBACK rx_aux_child_key_proc(HWND h, UINT m, WPARAM wp,
                                              LPARAM lp) {
    WNDPROC orig = (WNDPROC)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (m == WM_DROPFILES) { rx_handle_drop((HDROP)wp); return 0; }
    if (m == WM_KEYDOWN && (wp == VK_ESCAPE || wp == VK_F1)) {
        PostMessageW(GetParent(h), WM_CLOSE, 0, 0);
        return 0;
    }
    return CallWindowProcW(orig, h, m, wp, lp);
}
static const wchar_t *rx_aux_text(void) {
    return rx_tr(
    L"把舊目錄、zip 或磁碟檔拖進主視窗（拖到這個視窗也可以），就會自動匯入。\r\n\r\n"
    L"可以拖的東西：\r\n"
    L"・舊版 RetroX68K 整個目錄\r\n"
    L"・遊戲 zip，或軟碟映像（.dim/.xdf/.hdm/.d88）、.hdf 硬碟映像\r\n"
    L"・BIOS、MT-32 ROM、Info 標題／封面、saves 存檔\r\n\r\n"
    L"匯入時只複製，不會刪掉或搬走你拖進來的原檔；已經有的相同檔案會略過，內容不同的同名檔案不會覆寫。匯入完會自動重新掃描，遊戲馬上出現在清單裡。做了什麼都記在 Aux\\aux-log.txt。\r\n\r\n"
    L"也可以自己放：遊戲放 GAME\\<代號>\\，BIOS 放 engines\\roms\\x68k\\，MT-32 ROM 放 engines\\roms\\mt32\\，放好後按 F5 重新掃描。",
    L"Drag an old folder, a zip, or disk files into the main window (this window works too) and they are imported for you.\r\n\r\n"
    L"You can drop:\r\n"
    L"- a whole old RetroX68K folder\r\n"
    L"- a game zip, floppy images (.dim/.xdf/.hdm/.d88), or an .hdf hard-disk image\r\n"
    L"- BIOS, MT-32 ROMs, Info titles/covers, saves\r\n\r\n"
    L"Import only copies: your originals are never deleted or moved. Identical files are skipped, and a different file with the same name is never overwritten. The list rescans by itself when import finishes; what was done is logged in Aux\\aux-log.txt.\r\n\r\n"
    L"You can also place files yourself: games in GAME\\<CODE>\\, BIOS in engines\\roms\\x68k\\, MT-32 ROMs in engines\\roms\\mt32\\, then press F5 to rescan.",
    L"旧フォルダ、zip、ディスクファイルをメインウィンドウにドラッグすると（このウィンドウでも可）、自動で取り込まれます。\r\n\r\n"
    L"ドラッグできるもの：\r\n"
    L"・旧版RetroX68Kフォルダ全体\r\n"
    L"・ゲームzip、フロッピーイメージ（.dim/.xdf/.hdm/.d88）、.hdfハードディスクイメージ\r\n"
    L"・BIOS、MT-32 ROM、Infoのタイトル／カバー、saves\r\n\r\n"
    L"取り込みはコピーのみで、元のファイルは削除も移動もされません。同じファイルはスキップし、同名で内容が違うファイルは上書きしません。完了後は自動で再スキャンされ、ゲームが一覧に現れます。記録は Aux\\aux-log.txt です。\r\n\r\n"
    L"自分で置くこともできます：ゲームは GAME\\<CODE>\\、BIOSは engines\\roms\\x68k\\、MT-32 ROMは engines\\roms\\mt32\\ へ置いてF5で再スキャン。");
}
static LRESULT CALLBACK rx_aux_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_DROPFILES:
        rx_handle_drop((HDROP)wp);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        rx_fill(dc, &rc, g_br_bg);
        RECT header = {0, 0, rc.right, 48};
        rx_fill(dc, &header, g_br_header);
        rx_draw_text(dc, rx_tr(L"輔助（F1）：拖入舊目錄／zip／磁碟檔匯入",
                               L"Import helper (F1): drop an old folder / zip / disk files",
                               L"取込ヘルプ（F1）：旧フォルダ／zip／ディスクファイルをドラッグ"),
                     (RECT){24, 6, rc.right - 24, 42}, RX_GOLD,
                     g_font_f2_title, DT_LEFT | DT_VCENTER | DT_SINGLELINE |
                     DT_END_ELLIPSIS);
        rx_draw_text(dc, rx_tr(L"把檔案拖進主視窗即可匯入；按 Esc / F1 關閉這個視窗",
                               L"Drop files into the main window to import; Esc / F1 closes this window",
                               L"メインウィンドウにドラッグで取り込み。Esc / F1でこのウィンドウを閉じる"),
                     (RECT){24, rc.bottom - 36, rc.right - 24, rc.bottom - 6},
                     RX_MUTED, g_font_f2,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE:
        if (g_aux_edit)
            MoveWindow(g_aux_edit, 20, 56, LOWORD(lp) - 40,
                       HIWORD(lp) - 56 - 44, TRUE);
        return 0;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        return rx_ctlcolor((HDC)wp, (HWND)lp);
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE || wp == VK_F1) DestroyWindow(h);
        return 0;
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        g_aux = NULL;
        g_aux_edit = NULL;
        if (g_main) SetForegroundWindow(g_main);
        if (g_list) SetFocus(g_list);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
static void rx_aux(void) {
    if (g_aux) { SetForegroundWindow(g_aux); return; }
    static int registered = 0;
    if (!registered) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = rx_aux_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hbrBackground = g_br_bg;
        wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
        wc.lpszClassName = L"RetroX68KAux";
        RegisterClassW(&wc);
        registered = 1;
    }
    int fx, fy, fw, fh;
    rx_fit_dialog(820, 560, &fx, &fy, &fw, &fh);
    g_aux = CreateWindowExW(WS_EX_DLGMODALFRAME, L"RetroX68KAux",
        rx_tr(L"RetroX68K EMU 輔助（F1）", L"RetroX68K EMU Import (F1)",
              L"RetroX68K EMU 取込（F1）"),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME,
        fx, fy, fw, fh, g_main, NULL,
        GetModuleHandleW(NULL), NULL);
    RECT crc;
    GetClientRect(g_aux, &crc);
    g_aux_edit = CreateWindowExW(0, L"EDIT", rx_aux_text(),
        WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL,
        20, 56, crc.right - 40, crc.bottom - 100, g_aux, NULL, NULL, NULL);
    SendMessageW(g_aux_edit, WM_SETFONT, (WPARAM)g_font_f1, TRUE);
    SendMessageW(g_aux_edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELPARAM(14, 14));
    WNDPROC orig = (WNDPROC)SetWindowLongPtrW(
        g_aux_edit, GWLP_WNDPROC, (LONG_PTR)rx_aux_child_key_proc);
    SetWindowLongPtrW(g_aux_edit, GWLP_USERDATA, (LONG_PTR)orig);
    DragAcceptFiles(g_aux, TRUE);
    DragAcceptFiles(g_aux_edit, TRUE);
    ShowWindow(g_aux, SW_SHOW);
    SetFocus(g_aux_edit);
}

static void rx_preview(void) {
    int i = rx_sel();
    if (i < 0) return;
    static char cmd[RX_COMMAND];
    static wchar_t w[RX_COMMAND];
    rx_build_command(g_root, &g_games[i], &g_set, cmd, sizeof cmd);
    rx_wide(cmd, w, RX_COMMAND);
    MessageBoxW(g_main, w, L"啟動指令預覽", MB_OK);
}

/* --- F2 settings window (dark, synced) --- */
static HWND g_f2, g_f2_mode, g_f2_dev, g_f2_indev, g_f2_machine, g_f2_filter, g_f2_accel, g_f2_mount;
static HWND g_f2_tier, g_f2_tier_note;
static HWND g_f2_crt_scan, g_f2_crt_curve, g_f2_crt_mask, g_f2_crt_glow,
    g_f2_crt_vignette;
/* F2 mount definitions for the selected game (pending until Save):
   per HDD slot source 0=auto-scan 1=HDF/HDI image 2=none. */
static HWND g_f2_hdd_src[2], g_f2_hdd_path_ctl[2];
static char g_f2_hdd_path[2][RX_PATH];
static char g_f2_game_code[256];
/* F2 layout (Chang 2026-12-15: too big, confirm off-screen): smaller
   font, compact rows, window capped to the work area, rows live in a
   scrollable panel between a fixed header and a fixed footer whose
   Save/Cancel buttons are always visible. */
#define RX_F2_HEADER_H 48
#define RX_F2_FOOTER_H 56
static HWND g_f2_panel, g_f2_save, g_f2_cancel;
static int g_f2_scroll_y = 0, g_f2_content_h = 0;
static void rx_f2_scroll_to(int y) {
    if (!g_f2_panel) return;
    RECT rc;
    GetClientRect(g_f2_panel, &rc);
    int max_y = g_f2_content_h - rc.bottom;
    if (max_y < 0) max_y = 0;
    if (y < 0) y = 0;
    if (y > max_y) y = max_y;
    if (y == g_f2_scroll_y) return;
    int dy = g_f2_scroll_y - y;
    g_f2_scroll_y = y;
    ScrollWindowEx(g_f2_panel, 0, dy, NULL, NULL, NULL, NULL,
                   SW_SCROLLCHILDREN | SW_INVALIDATE | SW_ERASE);
    SCROLLINFO si = {sizeof si, SIF_POS, 0, 0, 0, y, 0};
    SetScrollInfo(g_f2_panel, SB_VERT, &si, TRUE);
    UpdateWindow(g_f2_panel);
}
static void rx_f2_scroll_info(void) {
    if (!g_f2_panel) return;
    RECT rc;
    GetClientRect(g_f2_panel, &rc);
    SCROLLINFO si = {sizeof si, SIF_RANGE | SIF_PAGE | SIF_POS, 0,
                     g_f2_content_h > 0 ? g_f2_content_h - 1 : 0,
                     (UINT)(rc.bottom > 0 ? rc.bottom : 1),
                     g_f2_scroll_y, 0};
    SetScrollInfo(g_f2_panel, SB_VERT, &si, TRUE);
    rx_f2_scroll_to(g_f2_scroll_y); /* re-clamp after resize */
}
static void rx_f2_ensure_visible(HWND ctl) {
    if (!g_f2_panel || !ctl || GetParent(ctl) != g_f2_panel) return;
    RECT rc, pc;
    GetWindowRect(ctl, &rc);
    MapWindowPoints(NULL, g_f2_panel, (POINT *)&rc, 2);
    GetClientRect(g_f2_panel, &pc);
    int h = rc.bottom - rc.top;
    if (h > 34) h = 34; /* combo rect includes dropdown extent */
    if (rc.top < 4) rx_f2_scroll_to(g_f2_scroll_y + rc.top - 8);
    else if (rc.top + h > pc.bottom - 4)
        rx_f2_scroll_to(g_f2_scroll_y + rc.top + h - pc.bottom + 8);
}
static LRESULT CALLBACK rx_f2_panel_proc(HWND h, UINT m, WPARAM wp,
                                         LPARAM lp) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        rx_fill(dc, &rc, g_br_bg);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: case WM_CTLCOLORLISTBOX:
        return rx_ctlcolor((HDC)wp, (HWND)lp);
    case WM_COMMAND: /* combo/checkbox notices go to the F2 window */
        if (g_f2) return SendMessageW(g_f2, m, wp, lp);
        return 0;
    case WM_VSCROLL: {
        RECT rc;
        GetClientRect(h, &rc);
        int y = g_f2_scroll_y;
        switch (LOWORD(wp)) {
        case SB_LINEUP: y -= 40; break;
        case SB_LINEDOWN: y += 40; break;
        case SB_PAGEUP: y -= rc.bottom - 40; break;
        case SB_PAGEDOWN: y += rc.bottom - 40; break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: {
            SCROLLINFO si = {sizeof si, SIF_TRACKPOS, 0, 0, 0, 0, 0};
            GetScrollInfo(h, SB_VERT, &si);
            y = si.nTrackPos;
            break;
        }
        case SB_TOP: y = 0; break;
        case SB_BOTTOM: y = g_f2_content_h; break;
        }
        rx_f2_scroll_to(y);
        return 0;
    }
    case WM_MOUSEWHEEL:
        rx_f2_scroll_to(g_f2_scroll_y -
                        GET_WHEEL_DELTA_WPARAM(wp) / 2);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
static HWND rx_f2_parent(void) { return g_f2_panel ? g_f2_panel : g_f2; }
/* F2 is pick-from-a-list, never type-it-yourself (Chang 2026-12-15:
   "選單沒下拉 要自己打"). Every value row is a CBS_DROPDOWNLIST
   combo (mouse dropdown works) and Left/Right cycle the choices;
   Up/Down/Tab move between rows; checkboxes toggle with Left/Right
   or Space. Esc cancels, F2/Enter saves. */
static int rx_f2_is_combo(HWND h) {
    wchar_t cls[32];
    return GetClassNameW(h, cls, 32) && !lstrcmpiW(cls, L"ComboBox");
}
static void rx_f2_cycle(HWND h, int dir) {
    if (rx_f2_is_combo(h)) {
        int n = (int)SendMessageW(h, CB_GETCOUNT, 0, 0);
        int cur = (int)SendMessageW(h, CB_GETCURSEL, 0, 0);
        if (n > 0) {
            cur = cur < 0 ? 0 : (cur + dir + n) % n;
            SendMessageW(h, CB_SETCURSEL, cur, 0);
            SendMessageW(GetParent(h), WM_COMMAND,
                         MAKEWPARAM(GetDlgCtrlID(h), CBN_SELCHANGE),
                         (LPARAM)h);
        }
    } else if ((GetWindowLongPtrW(h, GWL_STYLE) & BS_TYPEMASK) ==
               BS_AUTOCHECKBOX) {
        int on = SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED;
        SendMessageW(h, BM_SETCHECK, on ? BST_UNCHECKED : BST_CHECKED, 0);
    }
}
static void rx_f2_move_focus(HWND h, int backwards) {
    HWND next = GetNextDlgTabItem(GetParent(h), h, backwards);
    if (next) {
        SetFocus(next);
        rx_f2_ensure_visible(next);
    }
}
static LRESULT CALLBACK rx_f2_child_proc(HWND h, UINT m, WPARAM wp,
                                         LPARAM lp) {
    WNDPROC orig = (WNDPROC)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (m == WM_MOUSEWHEEL && GetParent(h) == g_f2_panel) {
        rx_f2_scroll_to(g_f2_scroll_y - GET_WHEEL_DELTA_WPARAM(wp) / 2);
        return 0;
    }
    if (m == WM_SETFOCUS) rx_f2_ensure_visible(h);
    if (m == WM_KEYDOWN) {
        int dropped = rx_f2_is_combo(h) &&
                      SendMessageW(h, CB_GETDROPPEDSTATE, 0, 0);
        if (wp == VK_ESCAPE && !dropped) {
            PostMessageW(g_f2, WM_CLOSE, 0, 0); /* cancel */
            return 0;
        }
        if (wp == VK_F2 || (wp == VK_RETURN && !dropped)) {
            PostMessageW(g_f2, WM_COMMAND, 1, 0); /* save */
            return 0;
        }
        if (!dropped && (wp == VK_LEFT || wp == VK_RIGHT)) {
            rx_f2_cycle(h, wp == VK_LEFT ? -1 : 1);
            return 0;
        }
        if (!dropped && (wp == VK_UP || wp == VK_DOWN)) {
            rx_f2_move_focus(h, wp == VK_UP);
            return 0;
        }
        if (wp == VK_TAB) {
            rx_f2_move_focus(h, GetKeyState(VK_SHIFT) < 0);
            return 0;
        }
    }
    return CallWindowProcW(orig, h, m, wp, lp);
}
static void rx_f2_subclass(HWND ctl) {
    WNDPROC orig = (WNDPROC)SetWindowLongPtrW(
        ctl, GWLP_WNDPROC, (LONG_PTR)rx_f2_child_proc);
    SetWindowLongPtrW(ctl, GWLP_USERDATA, (LONG_PTR)orig);
    SendMessageW(ctl, WM_SETFONT, (WPARAM)g_font_f2, TRUE);
}
/* Dropdown-list combo: mouse picks from the list, Left/Right cycle,
   typing is impossible by construction (CBS_DROPDOWNLIST). A current
   value outside the list is added so old ini values survive. */
static HWND rx_f2_combo(int x, int y, int w, const char *const *values,
                        int nvalues, const char *current) {
    HWND ctl = CreateWindowW(L"COMBOBOX", NULL,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST |
        WS_VSCROLL, x, y, w, 300, rx_f2_parent(), NULL, NULL, NULL);
    int sel = -1;
    for (int i = 0; i < nvalues; i++) {
        wchar_t vw[256];
        rx_wide(values[i], vw, 256);
        int idx = (int)SendMessageW(ctl, CB_ADDSTRING, 0, (LPARAM)vw);
        if (current && !lstrcmpiA(values[i], current)) sel = idx;
    }
    if (sel < 0 && current && current[0]) {
        wchar_t vw[256];
        rx_wide(current, vw, 256);
        sel = (int)SendMessageW(ctl, CB_INSERTSTRING, 0, (LPARAM)vw);
    }
    SendMessageW(ctl, CB_SETCURSEL, sel < 0 ? 0 : sel, 0);
    rx_f2_subclass(ctl);
    return ctl;
}
/* Dropdown with localized display labels; the caller reads the index
   and maps it to the stored value (language / load acceleration). */
static HWND rx_f2_combo_labels(int x, int y, int w,
                               const wchar_t *const *labels, int n,
                               int sel) {
    HWND ctl = CreateWindowW(L"COMBOBOX", NULL,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST |
        WS_VSCROLL, x, y, w, 300, rx_f2_parent(), NULL, NULL, NULL);
    for (int i = 0; i < n; i++)
        SendMessageW(ctl, CB_ADDSTRING, 0, (LPARAM)labels[i]);
    SendMessageW(ctl, CB_SETCURSEL, sel < 0 || sel >= n ? 0 : sel, 0);
    rx_f2_subclass(ctl);
    return ctl;
}
/* F2 grouping (畫面/聲音/操作) + changed-from-default mark (P1): a row
   whose current value differs from the global default gets a ● at the
   end of its label, refreshed live on every pick/toggle. Per-game Info
   overrides are not F2 values and are not marked here. */
struct RxF2Row {
    HWND label, ctl;
    const wchar_t *base;
    int kind; /* 0 combo text, 1 combo index, 2 checkbox */
    wchar_t def_text[64];
    int def_index, def_check;
};
static struct RxF2Row g_f2_rows[32];
static int g_f2_nrows = 0;
static void rx_f2_register(HWND label, HWND ctl, const wchar_t *base,
                           int kind, const wchar_t *def_text,
                           int def_index, int def_check) {
    if (g_f2_nrows >= 32) return;
    struct RxF2Row *r = &g_f2_rows[g_f2_nrows++];
    r->label = label; r->ctl = ctl; r->base = base; r->kind = kind;
    _snwprintf(r->def_text, 64, L"%s", def_text ? def_text : L"");
    r->def_index = def_index; r->def_check = def_check;
}
static void rx_f2_mark_refresh(void) {
    for (int i = 0; i < g_f2_nrows; i++) {
        struct RxF2Row *r = &g_f2_rows[i];
        int changed = 0;
        if (r->kind == 0) {
            wchar_t cur[128];
            GetWindowTextW(r->ctl, cur, 128);
            changed = lstrcmpiW(cur, r->def_text) != 0;
        } else if (r->kind == 1) {
            changed = (int)SendMessageW(r->ctl, CB_GETCURSEL, 0, 0) !=
                      r->def_index;
        } else {
            changed = (SendMessageW(r->ctl, BM_GETCHECK, 0, 0) ==
                       BST_CHECKED) != r->def_check;
        }
        wchar_t text[256];
        _snwprintf(text, 256, L"%s%s", r->base, changed ? L" ●" : L"");
        SetWindowTextW(r->label, text);
    }
}
/* Tier preset row (first row of F2 畫面, same concept as Flight):
   picking a tier rewrites the filter / CRT / load-accel controls
   below as one group; micro-adjusting any of those rows flips the
   tier label to 自訂. The note line says what the tier does. */
static const wchar_t *rx_tier_note(int tier) {
    if (tier == 0)
        return rx_tr(L"高畫質：CRT 全開＋開機加速。快電腦用。",
                     L"High: full CRT + boot accel. Fast PCs.",
                     L"高画質：CRT全開＋起動加速。速いPC向け。");
    if (tier == 1)
        return rx_tr(L"高效率（預設）：原圖＋自動 Warp，開機最快。低速電腦用。",
                     L"Efficiency (default): original picture + auto warp, fastest boot. Slow PCs.",
                     L"高効率（既定）：原画＋自動ワープ、起動最速。遅いPC向け。");
    return rx_tr(L"自訂：下方列已微調。左右切換檔位會重新整組套用。",
                 L"Custom: rows below were micro-adjusted. Pick a tier to re-apply a whole group.",
                 L"カスタム：下の行を微調整済み。档位を選ぶと一括適用。");
}
static void rx_f2_tier_note_refresh(int tier) {
    if (g_f2_tier_note) SetWindowTextW(g_f2_tier_note, rx_tier_note(tier));
}
/* Read the tier-relevant controls into a settings copy. */
static void rx_f2_read_tier_rows(RxSettings *t) {
    wchar_t w[256]; char num[64];
    *t = g_set;
    if (g_f2_filter) {
        GetWindowTextW(g_f2_filter, w, 256);
        rx_from_wide(w, num, sizeof num);
        rx_copy(t->filter, sizeof t->filter, rx_filter_canonical(num));
    }
    if (g_f2_crt_scan) {
        GetWindowTextW(g_f2_crt_scan, w, 256);
        rx_from_wide(w, num, sizeof num);
        t->crt_scan = rx_parse_percent(num, t->crt_scan);
    }
    if (g_f2_crt_curve) {
        GetWindowTextW(g_f2_crt_curve, w, 256);
        rx_from_wide(w, num, sizeof num);
        t->crt_curve = rx_parse_percent(num, t->crt_curve);
    }
    if (g_f2_crt_mask)
        t->crt_mask = SendMessageW(g_f2_crt_mask, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (g_f2_crt_glow)
        t->crt_glow = SendMessageW(g_f2_crt_glow, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (g_f2_crt_vignette)
        t->crt_vignette = SendMessageW(g_f2_crt_vignette, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (g_f2_accel) {
        static const char *const accels[] = {"off", "auto", "boot", "manual"};
        int ai = (int)SendMessageW(g_f2_accel, CB_GETCURSEL, 0, 0);
        if (ai >= 0 && ai < 4)
            rx_copy(t->load_accel, sizeof t->load_accel, accels[ai]);
    }
}
static void rx_f2_combo_set_text(HWND ctl, const char *value) {
    if (!ctl) return;
    wchar_t w[256];
    rx_wide(value, w, 256);
    int idx = (int)SendMessageW(ctl, CB_FINDSTRINGEXACT, (WPARAM)-1,
                                (LPARAM)w);
    if (idx >= 0) SendMessageW(ctl, CB_SETCURSEL, idx, 0);
}
/* Apply a tier pick to the controls below (live, before Save). */
static void rx_f2_tier_apply_controls(int tier) {
    if (tier < 0 || tier > 1) return;
    RxSettings t = g_set;
    rx_tier_apply(&t, tier);
    rx_f2_combo_set_text(g_f2_filter, t.filter);
    char num[16];
    snprintf(num, sizeof num, "%d", t.crt_scan);
    rx_f2_combo_set_text(g_f2_crt_scan, num);
    snprintf(num, sizeof num, "%d", t.crt_curve);
    rx_f2_combo_set_text(g_f2_crt_curve, num);
    if (g_f2_crt_mask)
        SendMessageW(g_f2_crt_mask, BM_SETCHECK,
                     t.crt_mask ? BST_CHECKED : BST_UNCHECKED, 0);
    if (g_f2_crt_glow)
        SendMessageW(g_f2_crt_glow, BM_SETCHECK,
                     t.crt_glow ? BST_CHECKED : BST_UNCHECKED, 0);
    if (g_f2_crt_vignette)
        SendMessageW(g_f2_crt_vignette, BM_SETCHECK,
                     t.crt_vignette ? BST_CHECKED : BST_UNCHECKED, 0);
    if (g_f2_accel) {
        int ai = rx_ieq(t.load_accel, "auto") ? 1
                 : rx_ieq(t.load_accel, "boot") ? 2
                 : rx_ieq(t.load_accel, "manual") ? 3 : 0;
        SendMessageW(g_f2_accel, CB_SETCURSEL, ai, 0);
    }
    rx_f2_tier_note_refresh(tier);
    rx_f2_mark_refresh();
}
/* A row below changed: tier label follows (match or 自訂). */
static void rx_f2_tier_sync(void) {
    if (!g_f2_tier) return;
    RxSettings t;
    rx_f2_read_tier_rows(&t);
    int tier = rx_tier_match(&t);
    SendMessageW(g_f2_tier, CB_SETCURSEL, tier, 0);
    rx_f2_tier_note_refresh(tier);
}
static int rx_f2_group(int y, const wchar_t *text, int id) {
    HWND lbl = CreateWindowW(L"STATIC", text, WS_CHILD | WS_VISIBLE,
                             24, y, 596, 20, rx_f2_parent(),
                             (HMENU)(LONG_PTR)id, NULL, NULL);
    SendMessageW(lbl, WM_SETFONT, (WPARAM)g_font_f2, TRUE);
    return y + 21; /* DOS F2 group/row pitch */
}
static HWND rx_f2_label(int x, int y, int w, const wchar_t *text) {
    HWND lbl = CreateWindowW(L"STATIC", text, WS_CHILD | WS_VISIBLE,
                             x, y, w, 20, rx_f2_parent(), NULL, NULL, NULL);
    SendMessageW(lbl, WM_SETFONT, (WPARAM)g_font_f2, TRUE);
    return lbl;
}
static void rx_f2_hdd_path_refresh(void) {
    for (int slot = 0; slot < 2; slot++) {
        if (!g_f2_hdd_path_ctl[slot]) continue;
        wchar_t w[RX_PATH];
        rx_wide(g_f2_hdd_path[slot][0] ? g_f2_hdd_path[slot] : "-",
                w, RX_PATH);
        SetWindowTextW(g_f2_hdd_path_ctl[slot], w);
    }
}
static int rx_f2_pick_image(char *out, size_t cap) {
    wchar_t file_w[RX_PATH] = L"";
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = g_f2;
    ofn.lpstrFile = file_w;
    ofn.nMaxFile = RX_PATH;
    ofn.lpstrFilter =
        L"HDD image (*.hdf;*.hdi)\0*.hdf;*.hdi\0All files (*.*)\0*.*\0";
    ofn.lpstrTitle = rx_tr(L"點選 HDF/HDI 映像", L"Pick an HDF/HDI image",
                           L"HDF/HDIイメージを選択");
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return 0;
    rx_from_wide(file_w, out, cap);
    return out[0] != 0;
}
/* Write the pending mount definitions to Info\<CODE>.ini (only the
   keys F2 owns; every other line is preserved). Returns 0 with a
   message shown when a chosen source has no path yet. */
static int rx_f2_mount_save(void) {
    if (!g_f2_game_code[0]) return 1;
    for (int slot = 0; slot < 2; slot++) {
        int src = g_f2_hdd_src[slot]
            ? (int)SendMessageW(g_f2_hdd_src[slot], CB_GETCURSEL, 0, 0)
            : 0;
        if (src == 1 && !g_f2_hdd_path[slot][0]) {
            MessageBoxW(g_f2,
                rx_tr(L"HDD 來源已選映像，但還沒點選路徑。請先點選，或改回自動掃描。",
                      L"An HDD source is an image but no path was picked yet. Pick one, or switch back to auto-scan.",
                      L"HDDソースがイメージですがパス未選択です。選択するか自動に戻してください。"),
                L"RetroX68K F2", MB_ICONWARNING);
            return 0;
        }
    }
    char info[RX_PATH], ini[RX_PATH], leaf[320];
    rx_join(info, sizeof info, g_root, "Info");
    rx_mkdir_p(info);
    snprintf(leaf, sizeof leaf, "%s.ini", g_f2_game_code);
    rx_join(ini, sizeof ini, info, leaf);
    int ok = 1;
    for (int slot = 0; slot < 2; slot++) {
        char hdd_key[8];
        snprintf(hdd_key, sizeof hdd_key, "Hdd%d", slot + 1);
        int src = g_f2_hdd_src[slot]
            ? (int)SendMessageW(g_f2_hdd_src[slot], CB_GETCURSEL, 0, 0)
            : 0;
        if (src == 1) /* HDF/HDI image */
            ok = rx_ini_set(ini, hdd_key, g_f2_hdd_path[slot]) && ok;
        else if (src == 2) /* none */
            ok = rx_ini_set(ini, hdd_key, "none") && ok;
        else /* auto-scan */
            ok = rx_ini_set(ini, hdd_key, NULL) && ok;
    }
    if (!ok)
        MessageBoxW(g_f2,
            rx_tr(L"Info ini 寫入失敗，掛載定義未儲存。",
                  L"Writing the Info ini failed; mount definitions were not saved.",
                  L"Info iniの書き込みに失敗し、マウント定義は保存されませんでした。"),
            L"RetroX68K F2", MB_ICONWARNING);
    return ok;
}
static LRESULT CALLBACK rx_f2_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        rx_fill(dc, &rc, g_br_bg);
        RECT header = {0, 0, rc.right, RX_F2_HEADER_H};
        rx_fill(dc, &header, g_br_header);
        rx_draw_text(dc, rx_tr(L"F2 設定", L"F2 Settings", L"F2 設定"), (RECT){24, 6, rc.right - 24, 42},
                     RX_GOLD, g_font_f2_title,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        RECT footer = {0, rc.bottom - RX_F2_FOOTER_H, rc.right, rc.bottom};
        rx_fill(dc, &footer, g_br_header);
        rx_draw_text(dc, rx_tr(L"↑↓選列 ←→選擇 滾輪捲動", L"Up/Down rows, Left/Right pick, wheel scrolls", L"↑↓行 ←→選択 ホイール"),
                     (RECT){24, footer.top + 8, rc.right - 260, rc.bottom - 8},
                     RX_MUTED, g_font_f2,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_CTLCOLOREDIT || m == WM_CTLCOLORSTATIC ||
        m == WM_CTLCOLORBTN || m == WM_CTLCOLORLISTBOX)
        return rx_ctlcolor((HDC)wp, (HWND)lp);
    if (m == WM_DRAWITEM) {
        rx_draw_button((DRAWITEMSTRUCT *)lp);
        return TRUE;
    }
    if (m == WM_COMMAND) {
        if (LOWORD(wp) >= 301 && LOWORD(wp) <= 304) {
            int id = LOWORD(wp);
            int slot = (id - 301) / 2;
            int action = (id - 301) % 2;
            if (action == 0) {
                if (rx_f2_pick_image(g_f2_hdd_path[slot], RX_PATH)) {
                    SendMessageW(g_f2_hdd_src[slot], CB_SETCURSEL, 1, 0);
                    rx_f2_hdd_path_refresh();
                }
            } else {
                g_f2_hdd_path[slot][0] = 0;
                SendMessageW(g_f2_hdd_src[slot], CB_SETCURSEL, 0, 0);
                rx_f2_hdd_path_refresh();
            }
            return 0;
        }
        if (LOWORD(wp) == 1) { /* save */
            if (!rx_f2_mount_save()) return 0;
            wchar_t w[256];
            GetWindowTextW(g_f2_mode, w, 256);
            rx_from_wide(w, g_set.midi_mode, sizeof g_set.midi_mode);
            GetWindowTextW(g_f2_dev, w, 256);
            rx_from_wide(w, g_set.midi_device, sizeof g_set.midi_device);
            GetWindowTextW(g_f2_indev, w, 256);
            rx_from_wide(w, g_set.midi_in_device, sizeof g_set.midi_in_device);
            if (!g_set.midi_in_device[0])
                rx_copy(g_set.midi_in_device, sizeof g_set.midi_in_device, "None");
            GetWindowTextW(g_f2_machine, w, 256);
            rx_from_wide(w, g_set.machine, sizeof g_set.machine);
            GetWindowTextW(g_f2_filter, w, 256);
            {
                char filter[64];
                rx_from_wide(w, filter, sizeof filter);
                rx_copy(g_set.filter, sizeof g_set.filter,
                        rx_filter_canonical(filter));
            }
            g_set.mount_window = SendMessageW(g_f2_mount, BM_GETCHECK, 0, 0) == BST_CHECKED;
            {
                /* Language is F3/main-header only; F2 never touches it. */
                static const char *const accels[] = {"off", "auto", "boot",
                                                     "manual"};
                int ai = (int)SendMessageW(g_f2_accel, CB_GETCURSEL, 0, 0);
                if (ai >= 0 && ai < 4) {
                    rx_copy(g_set.load_accel, sizeof g_set.load_accel,
                            accels[ai]);
                    g_set.boot_warp = ai == 1 || ai == 2;
                }
            }
            {
                char num[64];
                GetWindowTextW(g_f2_crt_scan, w, 256);
                rx_from_wide(w, num, sizeof num);
                g_set.crt_scan = rx_parse_percent(num, g_set.crt_scan);
                GetWindowTextW(g_f2_crt_curve, w, 256);
                rx_from_wide(w, num, sizeof num);
                g_set.crt_curve = rx_parse_percent(num, g_set.crt_curve);
            }
            g_set.crt_mask = SendMessageW(g_f2_crt_mask, BM_GETCHECK, 0, 0) == BST_CHECKED;
            g_set.crt_glow = SendMessageW(g_f2_crt_glow, BM_GETCHECK, 0, 0) == BST_CHECKED;
            g_set.crt_vignette = SendMessageW(g_f2_crt_vignette, BM_GETCHECK, 0, 0) == BST_CHECKED;
            if (!g_set.midi_device[0])
                rx_copy(g_set.midi_device, sizeof g_set.midi_device, "USB MIDI");
            g_set.perf_tier = rx_tier_match(&g_set);
            rx_settings_save(g_root, &g_set);
            if (g_f2_game_code[0])
                rx_copy(g_set.last_game, sizeof g_set.last_game,
                        g_f2_game_code);
            DestroyWindow(h);
            rx_rescan(); /* mount definitions apply immediately */
            return 0;
        }
        if (LOWORD(wp) == 2) { DestroyWindow(h); return 0; }
        if (HIWORD(wp) == CBN_SELCHANGE && (HWND)lp == g_f2_tier) {
            int tier = (int)SendMessageW(g_f2_tier, CB_GETCURSEL, 0, 0);
            if (tier >= 0 && tier <= 1) rx_f2_tier_apply_controls(tier);
            else rx_f2_tier_note_refresh(2);
        } else if (HIWORD(wp) == CBN_SELCHANGE ||
                   HIWORD(wp) == BN_CLICKED) {
            rx_f2_mark_refresh();
            rx_f2_tier_sync();
        }
    }
    if (m == WM_SIZE) {
        int cw = LOWORD(lp), ch = HIWORD(lp);
        if (g_f2_panel)
            MoveWindow(g_f2_panel, 0, RX_F2_HEADER_H, cw,
                       ch - RX_F2_HEADER_H - RX_F2_FOOTER_H, TRUE);
        if (g_f2_save)
            MoveWindow(g_f2_save, cw - 248, ch - RX_F2_FOOTER_H + 10,
                       104, 36, TRUE);
        if (g_f2_cancel)
            MoveWindow(g_f2_cancel, cw - 132, ch - RX_F2_FOOTER_H + 10,
                       104, 36, TRUE);
        rx_f2_scroll_info();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    if (m == WM_GETMINMAXINFO) {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        mm->ptMinTrackSize.x = 520;
        mm->ptMinTrackSize.y = 400;
        return 0;
    }
    if (m == WM_MOUSEWHEEL) {
        rx_f2_scroll_to(g_f2_scroll_y - GET_WHEEL_DELTA_WPARAM(wp) / 2);
        return 0;
    }
    if (m == WM_CLOSE) { DestroyWindow(h); return 0; }
    if (m == WM_DESTROY) {
        EnableWindow(g_main, TRUE);
        SetForegroundWindow(g_main);
        SetFocus(g_list);
        g_f2 = NULL;
        g_f2_panel = NULL;
        g_f2_save = g_f2_cancel = NULL;
        g_f2_scroll_y = 0;
        rx_refresh_buttons();
        SetWindowTextW(g_main, L"RetroX68K EMU — neetan fork");
        rx_refresh_detail();
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
static void rx_settings_dialog(void) {
    if (g_f2) { SetForegroundWindow(g_f2); return; }
    static int registered = 0;
    if (!registered) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = rx_f2_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hbrBackground = g_br_bg;
        wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
        wc.lpszClassName = L"RetroX68KF2";
        RegisterClassW(&wc);
        WNDCLASSW pc = {0};
        pc.lpfnWndProc = rx_f2_panel_proc;
        pc.hInstance = GetModuleHandleW(NULL);
        pc.hbrBackground = g_br_bg;
        pc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
        pc.lpszClassName = L"RetroX68KF2Panel";
        RegisterClassW(&pc);
        registered = 1;
    }
    int fx, fy, fw, fh;
    rx_fit_dialog(660, 760, &fx, &fy, &fw, &fh);
    g_f2 = CreateWindowExW(WS_EX_DLGMODALFRAME, L"RetroX68KF2",
        rx_tr(L"F2 設定", L"F2 Settings", L"F2 設定"),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME,
        fx, fy, fw, fh, g_main, NULL, GetModuleHandleW(NULL), NULL);
    RECT crc;
    GetClientRect(g_f2, &crc);
    g_f2_scroll_y = 0;
    g_f2_content_h = 0;
    g_f2_panel = CreateWindowExW(0, L"RetroX68KF2Panel", NULL,
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_CLIPCHILDREN,
        0, RX_F2_HEADER_H, crc.right,
        crc.bottom - RX_F2_HEADER_H - RX_F2_FOOTER_H,
        g_f2, NULL, GetModuleHandleW(NULL), NULL);
    g_f2_nrows = 0;
    /* Grouped rows (P1): 畫面 display / 聲音 sound / 操作 controls.
       Compact combo row = label + dropdown (50px, 16px font);
       ● marks a value changed from the global default, refreshed
       live. Rows live in the scroll panel; Save/Cancel stay in the
       fixed footer. Creation order is the visual order. */
    int y = 10;
    y = rx_f2_group(y, rx_tr(L"【畫面】", L"[Display]", L"【画面】"), 201);
    {
        const wchar_t *lbl_text = rx_tr(
            L"建議檔位（預設高效率；切換整組套用）",
            L"Recommended tier (default Efficiency; applies as a group)",
            L"おすすめ档位（既定は高効率。一括適用）");
        HWND lbl = rx_f2_label(24, y, 596, lbl_text);
        const wchar_t *tier_labels[3];
        tier_labels[0] = rx_tr(L"高畫質", L"High quality", L"高画質");
        tier_labels[1] = rx_tr(L"高效率（預設，開機最快）",
                               L"Efficiency (default, fastest boot)",
                               L"高効率（既定、起動最速）");
        tier_labels[2] = rx_tr(L"自訂", L"Custom", L"カスタム");
        int tier = g_set.perf_tier;
        if (tier < 0 || tier > 2) tier = rx_tier_match(&g_set);
        g_f2_tier = rx_f2_combo_labels(24, y + 20, 596, tier_labels, 3,
                                       tier);
        rx_f2_register(lbl, g_f2_tier, lbl_text, 1, NULL, 2, 0);
        y += 42;
        g_f2_tier_note = CreateWindowW(L"STATIC", rx_tier_note(tier),
            WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS,
            24, y, 596, 22, rx_f2_parent(), NULL, NULL, NULL);
        SendMessageW(g_f2_tier_note, WM_SETFONT, (WPARAM)g_font_f2, TRUE);
        y += 26;
    }
    {
        const wchar_t *lbl_text = rx_tr(L"濾鏡 Filter（高效率預設 original）",
                                        L"Filter (Efficiency default: original)",
                                        L"フィルター（高効率の既定 original）");
        HWND lbl = rx_f2_label(24, y, 596, lbl_text);
        static const char *const filters[] = {"original", "bilinear",
                                              "pixelart", "crt"};
        g_f2_filter = rx_f2_combo(24, y + 20, 596, filters, 4,
                                  rx_filter_canonical(g_set.filter));
        rx_f2_register(lbl, g_f2_filter, lbl_text, 0, L"original", 0, 0);
        y += 42;
    }
    /* CRT filter (SSF2T-style): scan/curve percent dropdowns
       (0..100 step 10, Left/Right cycle) + three toggles. */
    {
        static const char *const pcts[] = {"0", "10", "20", "30", "40", "50",
                                           "60", "70", "80", "90", "100"};
        struct { const wchar_t *label; int x; HWND *edit; int value;
                 const wchar_t *def; } crt_rows[] = {
            {rx_tr(L"CRT 掃描線 %（預設 60）", L"CRT scanline % (60)",
                   L"CRT走査線 %（60）"), 24, &g_f2_crt_scan,
             g_set.crt_scan, L"60"},
            {rx_tr(L"CRT 曲率 %（預設 30）", L"CRT curvature % (30)",
                   L"CRT曲率 %（30）"), 330, &g_f2_crt_curve,
             g_set.crt_curve, L"30"},
        };
        for (int i = 0; i < 2; i++) {
            HWND lbl = rx_f2_label(crt_rows[i].x, y, 290, crt_rows[i].label);
            char cur[16];
            snprintf(cur, sizeof cur, "%d", crt_rows[i].value);
            *crt_rows[i].edit = rx_f2_combo(crt_rows[i].x, y + 20, 290,
                                            pcts, 11, cur);
            rx_f2_register(lbl, *crt_rows[i].edit, crt_rows[i].label, 0,
                           crt_rows[i].def, 0, 0);
        }
        y += 42;
        struct { const wchar_t *label; int x, dy; HWND *box; int value;
                 int def; } crt_boxes[] = {
            {rx_tr(L"磷光罩（預設開）", L"Phosphor mask (on)", L"マスク（オン）"), 24, 0, &g_f2_crt_mask, g_set.crt_mask, 1},
            {rx_tr(L"輝光（預設開）", L"Glow (on)", L"グロー（オン）"), 330, 0, &g_f2_crt_glow, g_set.crt_glow, 1},
            {rx_tr(L"暗角（預設開）", L"Vignette (on)", L"ビネット（オン）"), 24, 28, &g_f2_crt_vignette, g_set.crt_vignette, 1},
        };
        for (int i = 0; i < 3; i++) {
            *crt_boxes[i].box = CreateWindowW(L"BUTTON", crt_boxes[i].label,
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                crt_boxes[i].x, y + crt_boxes[i].dy, 290, 28,
                rx_f2_parent(), NULL,
                NULL, NULL);
            SendMessageW(*crt_boxes[i].box, BM_SETCHECK,
                         crt_boxes[i].value ? BST_CHECKED : BST_UNCHECKED, 0);
            rx_f2_subclass(*crt_boxes[i].box);
            rx_f2_register(*crt_boxes[i].box, *crt_boxes[i].box,
                           crt_boxes[i].label, 2, NULL, 0, crt_boxes[i].def);
        }
        y += 58;
    }
    y = rx_f2_group(y, rx_tr(L"【聲音】", L"[Sound]", L"【サウンド】"), 202);
    {
        const wchar_t *lbl_text = rx_tr(
            L"MIDI 模式（external=SC-8850 / mt32=內建 Munt / off）",
            L"MIDI mode (external=SC-8850 / mt32=built-in Munt / off)",
            L"MIDIモード（external=SC-8850 / mt32=内蔵Munt / off）");
        HWND lbl = rx_f2_label(24, y, 596, lbl_text);
        static const char *const modes[] = {"external", "mt32", "off", "internal"};
        g_f2_mode = rx_f2_combo(24, y + 20, 596, modes, 4, g_set.midi_mode);
        rx_f2_register(lbl, g_f2_mode, lbl_text, 0, L"external", 0, 0);
        y += 42;
    }
    {
        const wchar_t *lbl_text = rx_tr(
            L"MIDI 裝置（系統裝置，預設 USB MIDI）",
            L"MIDI device (system devices, default USB MIDI)",
            L"MIDIデバイス（システム、既定 USB MIDI）");
        HWND lbl = rx_f2_label(24, y, 596, lbl_text);
        /* MIDI device: enumerate the system's outputs (USB MIDI /
           SC-8850 etc.) so nobody types a device name by hand. */
        char devs[16][128];
        const char *dev_ptrs[16];
        int ndev = 0;
        rx_copy(devs[ndev], 128, "USB MIDI"); dev_ptrs[ndev] = devs[ndev]; ndev++;
        UINT nout = midiOutGetNumDevs();
        for (UINT i = 0; i < nout && ndev < 16; i++) {
            MIDIOUTCAPSA caps;
            if (midiOutGetDevCapsA(i, &caps, sizeof caps) != MMSYSERR_NOERROR)
                continue;
            int dup = 0;
            for (int j = 0; j < ndev; j++)
                if (!lstrcmpiA(devs[j], caps.szPname)) dup = 1;
            if (dup || !caps.szPname[0]) continue;
            rx_copy(devs[ndev], 128, caps.szPname);
            dev_ptrs[ndev] = devs[ndev]; ndev++;
        }
        g_f2_dev = rx_f2_combo(24, y + 20, 596, dev_ptrs, ndev,
                               g_set.midi_device);
        rx_f2_register(lbl, g_f2_dev, lbl_text, 0, L"USB MIDI", 0, 0);
        y += 42;
    }
    {
        const wchar_t *lbl_text = rx_tr(
            L"MIDI In 裝置（鍵盤輸入，預設 None=不開啟）",
            L"MIDI In device (keyboard input, default None = off)",
            L"MIDI Inデバイス（キーボード入力、既定 None＝オフ）");
        HWND lbl = rx_f2_label(24, y, 596, lbl_text);
        /* MIDI In: None first (the default; opens nothing), then the
           system's inputs so the keyboard is picked, never typed. */
        char indevs[16][128];
        const char *indev_ptrs[16];
        int nindev = 0;
        rx_copy(indevs[nindev], 128, "None");
        indev_ptrs[nindev] = indevs[nindev]; nindev++;
        UINT nin = midiInGetNumDevs();
        for (UINT i = 0; i < nin && nindev < 16; i++) {
            MIDIINCAPSA caps;
            if (midiInGetDevCapsA(i, &caps, sizeof caps) != MMSYSERR_NOERROR)
                continue;
            int dup = 0;
            for (int j = 0; j < nindev; j++)
                if (!lstrcmpiA(indevs[j], caps.szPname)) dup = 1;
            if (dup || !caps.szPname[0]) continue;
            rx_copy(indevs[nindev], 128, caps.szPname);
            indev_ptrs[nindev] = indevs[nindev]; nindev++;
        }
        g_f2_indev = rx_f2_combo(24, y + 20, 596, indev_ptrs, nindev,
                                 g_set.midi_in_device[0]
                                     ? g_set.midi_in_device : "None");
        rx_f2_register(lbl, g_f2_indev, lbl_text, 0, L"None", 0, 0);
        y += 42;
    }
    y = rx_f2_group(y, rx_tr(L"【操作】", L"[Controls]", L"【操作】"), 203);
    {
        const wchar_t *lbl_text = rx_tr(L"機型", L"Model", L"機種");
        HWND lbl = rx_f2_label(24, y, 596, lbl_text);
        const char *machines[1] = {"x68000"};
        g_f2_machine = rx_f2_combo(24, y + 20, 596, machines, 1,
                                   "x68000");
        rx_f2_register(lbl, g_f2_machine, lbl_text, 0, L"x68000", 0, 0);
        y += 42;
    }
    {
        const wchar_t *lbl_text = rx_tr(
            L"開機／載入加速（高效率預設自動 Warp）",
            L"Boot/load acceleration (Efficiency default: auto warp)",
            L"起動／ロード加速（高効率の既定は自動ワープ）");
        HWND lbl = rx_f2_label(24, y, 596, lbl_text);
        const wchar_t *accel_labels[4];
        accel_labels[0] = rx_accel_label("off");
        accel_labels[1] = rx_accel_label("auto");
        accel_labels[2] = rx_accel_label("boot");
        accel_labels[3] = rx_accel_label("manual");
        int ai = rx_ieq(g_set.load_accel, "auto") ? 1
                 : rx_ieq(g_set.load_accel, "boot") ? 2
                 : rx_ieq(g_set.load_accel, "manual") ? 3 : 0;
        g_f2_accel = rx_f2_combo_labels(24, y + 20, 596, accel_labels, 4, ai);
        rx_f2_register(lbl, g_f2_accel, lbl_text, 1, NULL, 1, 0); /* default auto */
        y += 42;
    }
    /* Mount definitions for the selected game: HDD1/HDD2 each pick
       auto-scan / HDF·HDI image / none by clicking (never typing).
       Save writes Info\<CODE>.ini. */
    {
        int sel = rx_sel();
        RxGame *g = sel >= 0 ? &g_games[sel] : NULL;
        rx_copy(g_f2_game_code, sizeof g_f2_game_code,
                g ? rx_canonical_code(g->code) : "");
        wchar_t group_w[256];
        _snwprintf(group_w, 256,
            rx_tr(L"【掛載 HDD】目前遊戲 %hs（儲存寫 Info，取消不動）",
                  L"[Mount HDD] current game %hs (Save writes Info; Cancel changes nothing)",
                  L"【HDDマウント】現在のゲーム %hs（保存でInfoへ、取消は無変更）"),
            g ? g_f2_game_code : "-");
        /* group_w holds UTF-8 code inside wide text; codes are ASCII */
        y = rx_f2_group(y, group_w, 204);
        const wchar_t *src_labels[3];
        src_labels[0] = rx_tr(L"自動掃描 GAME 目錄", L"Auto-scan GAME folder", L"GAMEフォルダ自動スキャン");
        src_labels[1] = rx_tr(L"HDF/HDI 映像檔（點選）", L"HDF/HDI image file (pick)", L"HDF/HDIイメージファイル（選択）");
        src_labels[2] = rx_tr(L"不掛載", L"Not mounted", L"マウントしない");
        for (int slot = 0; slot < 2; slot++) {
            int src = 0;
            g_f2_hdd_path[slot][0] = 0;
            if (g) {
                if (g->hdd_explicit[slot][0]) {
                    src = 1;
                    rx_copy(g_f2_hdd_path[slot], RX_PATH,
                            g->hdd_explicit[slot]);
                } else if (g->hdd_explicit_none[slot]) {
                    src = 2;
                }
            }
            wchar_t lbl_w[128];
            _snwprintf(lbl_w, 128, L"HDD%d %s", slot + 1,
                rx_tr(L"來源", L"source", L"ソース"));
            rx_f2_label(24, y, 596, lbl_w);
            g_f2_hdd_src[slot] = rx_f2_combo_labels(24, y + 20, 596,
                                                   src_labels, 3, src);
            y += 42;
            g_f2_hdd_path_ctl[slot] = CreateWindowW(L"STATIC", L"-",
                WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP |
                SS_ENDELLIPSIS, 24, y, 596, 22, rx_f2_parent(),
                NULL, NULL, NULL);
            SendMessageW(g_f2_hdd_path_ctl[slot], WM_SETFONT,
                         (WPARAM)g_font_f2, TRUE);
            y += 24;
            const wchar_t *btns[2];
            btns[0] = rx_tr(L"點選映像…", L"Pick image...", L"イメージ選択…");
            btns[1] = rx_tr(L"清除", L"Clear", L"クリア");
            for (int b = 0; b < 2; b++) {
                HWND btn = CreateWindowW(L"BUTTON", btns[b],
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                    24 + b * 202, y, 192, 32, rx_f2_parent(),
                    (HMENU)(LONG_PTR)(301 + slot * 2 + b), NULL, NULL);
                rx_f2_subclass(btn);
            }
            y += 40;
        }
        rx_f2_hdd_path_refresh();
    }
    {
        const wchar_t *lbl_text = rx_tr(
            L"掛載小窗啟動時顯示（未勾選縮小常駐工作列；需換片時自動跳出）",
            L"Show mount window at start (unchecked: minimized on taskbar; pops up when a swap is needed)",
            L"起動時にマウント小窓表示（未チェックはタスクバー常駐。交換時に自動表示）");
        g_f2_mount = CreateWindowW(L"BUTTON", lbl_text,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
            24, y, 596, 28, rx_f2_parent(), NULL, NULL, NULL);
        SendMessageW(g_f2_mount, BM_SETCHECK,
                     g_set.mount_window ? BST_CHECKED : BST_UNCHECKED, 0);
        rx_f2_subclass(g_f2_mount);
        rx_f2_register(g_f2_mount, g_f2_mount, lbl_text, 2, NULL, 0, 0);
        y += 36;
    }
    rx_f2_mark_refresh();
    HWND note = CreateWindowW(L"STATIC",
        rx_tr(L"儲存至 RetroX68K.ini（使用者資料，更新包不覆蓋）。●＝已改離全域預設。語言在主頁右上按 F3 切換，F2 不重複。Esc 取消，F2／Enter 儲存。",
              L"Saved to RetroX68K.ini (user data; updates never overwrite it). \u25cf = changed from the global default. Language text applies now, the font at next launch. Esc cancels, F2/Enter saves.",
              L"RetroX68K.iniに保存（ユーザーデータ、更新で上書きしません）。\u25cf\uff1d全体の既定から変更済み。言語の文字は即時、フォントは次回起動時に適用。Esc取消、F2/Enter保存。"),
        WS_CHILD | WS_VISIBLE, 24, y, 596, 44, rx_f2_parent(), NULL, NULL, NULL);
    SendMessageW(note, WM_SETFONT, (WPARAM)g_font_f2, TRUE);
    g_f2_content_h = y + 52;
    /* Fixed footer: Save/Cancel always visible, never scrolled away. */
    GetClientRect(g_f2, &crc);
    g_f2_save = CreateWindowW(L"BUTTON",
                  rx_tr(L"儲存", L"Save", L"保存"),
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                  crc.right - 248, crc.bottom - RX_F2_FOOTER_H + 10,
                  104, 36, g_f2, (HMENU)1, NULL, NULL);
    g_f2_cancel = CreateWindowW(L"BUTTON",
                  rx_tr(L"取消", L"Cancel", L"取消"),
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                  crc.right - 132, crc.bottom - RX_F2_FOOTER_H + 10,
                  104, 36, g_f2, (HMENU)2, NULL, NULL);
    rx_f2_subclass(g_f2_save);
    rx_f2_subclass(g_f2_cancel);
    /* Shrink to fit content when the work area allows; otherwise the
       panel scrolls and the footer stays put. */
    {
        RECT wr = {0, 0, 660,
                   RX_F2_HEADER_H + g_f2_content_h + RX_F2_FOOTER_H};
        AdjustWindowRectEx(&wr, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU |
                            WS_THICKFRAME, FALSE, WS_EX_DLGMODALFRAME);
        rx_fit_dialog(wr.right - wr.left, wr.bottom - wr.top,
                      &fx, &fy, &fw, &fh);
        SetWindowPos(g_f2, NULL, fx, fy, fw, fh, SWP_NOZORDER);
    }
    rx_f2_scroll_info();
    EnableWindow(g_main, FALSE);
    ShowWindow(g_f2, SW_SHOW);
    SetFocus(g_f2_tier ? g_f2_tier : g_f2_filter);
}

static LRESULT CALLBACK rx_list_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_DROPFILES) { rx_handle_drop((HDROP)wp); return 0; }
    if (m == WM_KEYDOWN) {
        switch (wp) {
        case VK_RETURN: rx_launch(); return 0;
        case VK_F1: rx_aux(); return 0;
        case VK_F2: rx_settings_dialog(); return 0;
        case VK_F3: rx_cycle_language(); return 0;
        case VK_F4: rx_help(); return 0;
        case VK_F5: rx_rescan(); return 0;
        case VK_ESCAPE: PostMessageW(g_main, WM_CLOSE, 0, 0); return 0;
        }
    }
    if (m == WM_LBUTTONDBLCLK) { rx_launch(); return 0; }
    return CallWindowProcW(g_list_orig, h, m, wp, lp);
}
static LRESULT CALLBACK rx_main_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case 101: rx_launch(); break;
        case 102: rx_aux(); break;
        case 103: rx_settings_dialog(); break;
        case 107: rx_help(); break;
        case 104: rx_rescan(); break;
        case 105: rx_preview(); break;
        case 106: /* listbox selection */
            if (HIWORD(wp) == LBN_SELCHANGE) {
                g_notice[0] = 0;
                rx_remember_selection(1);
                rx_refresh_detail();
            }
            break;
        }
        return 0;
    case WM_DROPFILES:
        rx_handle_drop((HDROP)wp);
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_F1) rx_aux();
        else if (wp == VK_F2) rx_settings_dialog();
        else if (wp == VK_F3) rx_cycle_language();
        else if (wp == VK_F4) rx_help();
        else if (wp == VK_F5) rx_rescan();
        else if (wp == VK_ESCAPE) PostMessageW(h, WM_CLOSE, 0, 0);
        return 0;
    case WM_PAINT:
        rx_paint_main(h);
        return 0;
    case WM_ERASEBKGND:
        return 1; /* WM_PAINT fills everything; avoid light flash */
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORLISTBOX:
        return rx_ctlcolor((HDC)wp, (HWND)lp);
    case WM_MEASUREITEM: {
        MEASUREITEMSTRUCT *mi = (MEASUREITEMSTRUCT *)lp;
        if (mi->CtlID == 106) mi->itemHeight = 58;
        return TRUE;
    }
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT *d = (DRAWITEMSTRUCT *)lp;
        if (d->CtlID == 106) rx_draw_list_item(d);
        else rx_draw_button(d);
        return TRUE;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        mm->ptMinTrackSize.x = 960;
        mm->ptMinTrackSize.y = 640;
        return 0;
    }
    case WM_SIZE:
        rx_layout(LOWORD(lp), HIWORD(lp));
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_CLOSE:
        rx_remember_selection(1); /* last selection + scroll (P0) */
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        if (g_cover_img) { GdipDisposeImage(g_cover_img); g_cover_img = NULL; }
        if (g_gdiplus_token) GdiplusShutdown(g_gdiplus_token);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

/* DPI: Chang's 2026-12-15 screenshot proved the bug -- RetroDOS
   (SDL, DPI-aware) drew its 1280x800 menu 1:1 (row pitch 60px on
   screen) while this DPI-unaware Win32 menu was bitmap-scaled by
   Windows at 125% (row pitch 75px, brand glyph 32px vs DOS 24px).
   Declare per-monitor DPI awareness before any window exists so
   client coordinates are physical pixels, exactly like RetroDOS,
   on any display scaling. Dynamic lookup keeps old Windows safe. */
static void rx_dpi_aware(void) {
    HMODULE u = GetModuleHandleW(L"user32.dll");
    if (u) {
        typedef BOOL (WINAPI *SetCtxFn)(HANDLE);
        SetCtxFn set_ctx = (SetCtxFn)GetProcAddress(
            u, "SetProcessDpiAwarenessContext");
        /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (HANDLE)-4 */
        if (set_ctx && set_ctx((HANDLE)(INT_PTR)-4)) return;
        typedef BOOL (WINAPI *SetAwareFn)(void);
        SetAwareFn set_aware = (SetAwareFn)GetProcAddress(
            u, "SetProcessDPIAware");
        if (set_aware) set_aware();
    }
}
int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show) {
    rx_dpi_aware(); /* physical pixels like RetroDOS; see above */
    (void)prev;
    (void)cmdline;
    wchar_t exe[RX_PATH];
    GetModuleFileNameW(NULL, exe, RX_PATH);
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (slash) *slash = 0;
    rx_from_wide(exe, g_root, sizeof g_root);
    rx_copy(g_root_known, sizeof g_root_known, g_root);
    rx_settings_load(g_root, &g_set);
    /* Arguments (Unicode-safe): [--mount-window|--no-mount-window]
       [<GAME subdir name>] for direct launch, or the internal
       --mount-child mode the launcher spawns for the second window.
       No game name = the menu UI. */
    int argc_w = 0;
    wchar_t **argv_w = CommandLineToArgvW(GetCommandLineW(), &argc_w);
    char want[256] = "";
    if (argv_w) {
        for (int i = 1; i < argc_w; i++) {
            if (!wcscmp(argv_w[i], L"--mount-window")) {
                g_mount_override = 1;
            } else if (!wcscmp(argv_w[i], L"--no-mount-window")) {
                g_mount_override = 0;
            } else if (!wcscmp(argv_w[i], L"--mount-child") &&
                       i + 5 < argc_w) {
                char port_file[RX_PATH], title[256], dir[RX_PATH],
                     machine[64], pid_text[32];
                rx_from_wide(argv_w[i + 1], port_file, sizeof port_file);
                rx_from_wide(argv_w[i + 2], pid_text, sizeof pid_text);
                rx_from_wide(argv_w[i + 3], title, sizeof title);
                rx_from_wide(argv_w[i + 4], dir, sizeof dir);
                rx_from_wide(argv_w[i + 5], machine, sizeof machine);
                DWORD pid = (DWORD)strtoul(pid_text, NULL, 10);
                int visible = i + 6 < argc_w &&
                              !wcscmp(argv_w[i + 6], L"1");
                LocalFree(argv_w);
                return rx_mount_child_main(port_file, pid, title, dir,
                                           machine, visible);
            } else if (argv_w[i][0] != L'-' && !want[0]) {
                rx_from_wide(argv_w[i], want, sizeof want);
            }
            /* Unknown flags are ignored; a game name still wins. */
        }
        LocalFree(argv_w);
    }
    /* No-UI direct launch: RetroX68K.exe DRACULA_X68K
       (case-insensitive, quotes handled by the argv split). Scans
       GAME\, launches that subdir's media directly, no menu. The
       mount window defaults on here (--no-mount-window turns it
       off); it lives in its own child process, so this launcher
       still exits right away. */
    if (want[0]) {
        g_ngames = rx_scan_games(g_root, &g_set, g_games, RX_MAX_GAMES);
        for (int i = 0; i < g_ngames; i++)
            if (rx_ieq(g_games[i].code, want)) { g_direct_index = i; break; }
        if (g_direct_index < 0) {
            wchar_t w[512];
            rx_wide(want, w, 512);
            MessageBoxW(NULL, w, L"RetroX68K: GAME subdir not found",
                        MB_ICONWARNING);
            return 1;
        }
        rx_theme_init();
        rx_launch();
        return 0;
    }
    rx_theme_init();
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = rx_main_proc;
    wc.hInstance = inst;
    wc.hbrBackground = g_br_bg;
    wc.lpszClassName = L"RetroX68KMain";
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
    RegisterClassW(&wc);
    WNDCLASSW cc = {0};
    cc.lpfnWndProc = rx_cover_proc;
    cc.hInstance = inst;
    cc.hbrBackground = g_br_inset;
    cc.lpszClassName = L"RetroX68KCover";
    RegisterClassW(&cc);
    RECT main_rect = {0, 0, 1280, 800}; /* DOS client size */
    AdjustWindowRect(&main_rect, WS_OVERLAPPEDWINDOW, FALSE);
    g_main = CreateWindowW(L"RetroX68KMain", L"RetroX68K EMU — neetan fork",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
        main_rect.right - main_rect.left,
        main_rect.bottom - main_rect.top, NULL, NULL, inst, NULL);
    g_list = CreateWindowExW(0, L"LISTBOX", L"",
        WS_CHILD | WS_VISIBLE | LBS_NOTIFY | LBS_OWNERDRAWFIXED |
        LBS_HASSTRINGS | WS_BORDER,
        24, 84, 480, 600, g_main, (HMENU)106, inst, NULL);
    SendMessageW(g_list, LB_SETITEMHEIGHT, 0, 60); /* DOS row pitch */
    g_list_orig = (WNDPROC)SetWindowLongPtrW(g_list, GWLP_WNDPROC,
                                             (LONG_PTR)rx_list_proc);
    g_cover = CreateWindowW(L"RetroX68KCover", L"",
        WS_CHILD | WS_VISIBLE, 528, 84, 700, 360, g_main, NULL, inst, NULL);
    g_detail = CreateWindowExW(0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_BORDER,
        528, 500, 700, 200, g_main, NULL, inst, NULL);
    SendMessageW(g_detail, WM_SETFONT, (WPARAM)g_font_detail, TRUE);
    SendMessageW(g_detail, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELPARAM(12, 12));
    g_detail_orig = (WNDPROC)SetWindowLongPtrW(
        g_detail, GWLP_WNDPROC, (LONG_PTR)rx_detail_proc);
    /* F1 aux import: dropping an old folder / zip / disk files anywhere
       on the main window (list, cover and detail included, they cover
       most of it) runs Aux\aux.py and rescans. The message filter keeps
       drops working even if this process runs elevated. */
    DragAcceptFiles(g_main, TRUE);
    DragAcceptFiles(g_list, TRUE);
    DragAcceptFiles(g_cover, TRUE);
    DragAcceptFiles(g_detail, TRUE);
    ChangeWindowMessageFilterEx(g_main, WM_DROPFILES, MSGFLT_ALLOW, NULL);
    ChangeWindowMessageFilterEx(g_main, WM_COPYDATA, MSGFLT_ALLOW, NULL);
    ChangeWindowMessageFilterEx(g_main, 0x0049 /* WM_COPYGLOBALDATA */,
                                MSGFLT_ALLOW, NULL);
    g_status = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                             24, 756, 640, 28, g_main, NULL, inst, NULL);
    SendMessageW(g_status, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    {
        const int btn_ids[6] = {101, 102, 103, 107, 104, 105};
        for (int i = 0; i < 6; i++) {
        HWND b = CreateWindowW(L"BUTTON", L"",
                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                      700 + i * 112, 752, 104, 34, g_main,
                      (HMENU)(LONG_PTR)btn_ids[i], inst, NULL);
        SendMessageW(b, WM_SETFONT, (WPARAM)g_font_btn, TRUE);
        g_btns[i] = b;
        }
    }
    rx_refresh_buttons();
    {
        RECT rc;
        GetClientRect(g_main, &rc);
        rx_layout(rc.right, rc.bottom);
    }
    rx_rescan();
    ShowWindow(g_main, show);
    UpdateWindow(g_main);
    SetFocus(g_list);
    /* First run / nothing imported yet: open the F1 aux window right
       away so dragging files in is the obvious next step. */
    if (!rx_any_game_media()) rx_aux();
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
#endif
