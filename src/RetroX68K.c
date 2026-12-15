/*
 * RetroX68K launcher (UI / packaging layer only) — 2026-12-14
 *
 * Private research. Contains NO game assets, NO ROMs, NO disk images.
 * Engine is external: engines\neetan.exe (neetandev/neetan fork, BSD-3,
 * maintained on the main line in engine-src/ — this file does not touch it).
 *
 * Layout (aligned with RetroDOS / RetroPC98: UI synced, engines separate,
 * shared GameDB format):
 *   RetroX68K.exe          this launcher
 *   RetroX68K.ini          F2 settings (user data; updates must not overwrite)
 *   GAME\\<CODE>\\           user-supplied floppy/.hdf images, or .zip media
 *   Info\<CODE>.ini/.jpg   title / MediaZip= / Disks= / Hdd= + cover
 *   engines\neetan.exe     external engine (placed by main line / user)
 *   saves\<CODE>\media\    persistent working copies extracted from .zip
 *
 * Engine CLI (verified against neetan doc/command-line.md + disk-images.md):
 *   engines\neetan.exe --settings engines\neetan.conf --machine <MODEL>
 *       --crt on|off --scaling nearest|bilinear|pixelart
 *       --crt-scan 60 --crt-curve 30 --crt-mask on --crt-glow on
 *       --crt-vignette on --midi external --midi-device <substring>
 *       (or --midi mt32 --mt32-roms engines\roms\mt32 for built-in Munt)
 *       [--midi-in-device <substring>]  (F2 MIDI In, default None = not
 *       passed and no host input opened; selecting a device installs
 *       the CZ-6BM1 card even when MidiMode is off/mt32, for sequencer
 *       recording from a host MIDI keyboard)
 *       [--fdd1 <disk> ...] [--fdd2 <disk> ...] [--hdd1 <hdf>] [--hdd2 <hdf>]
 * Disk 1 starts in FDD1 and Disk 2 in FDD2, so a two-disk game needs no
 * swapping. Disk 3+ are registered in BOTH drives' swap lists; the user
 * swaps with Right Ctrl+1 (FDD1) or Right Ctrl+2 (FDD2). X68000 HDD images
 * must be headerless .hdf (SASI on the original model, SCSI on SUPER/XVI);
 * PC-98-style .hdi is deliberately not passed to the engine. A .zip in the
 * game folder is a collection container: only known floppy/.hdf entries are
 * extracted once to saves\<CODE>\media\<zip-stem>\ and that writable copy is
 * reused, so in-image saves survive. A changed zip never silently replaces a
 * modified working copy (hash marker + explicit backup/keep choice). The ZIP
 * reader, inflate, CRC32 and SHA-256 below are clean-room launcher code; no
 * third-party unzip code and no external 7-Zip dependency. Bezel remains an
 * F2 concept. Alt+Enter / F11 / F12 belong to the engine GUI (see F1).
 *
 * Menu UI (2026-12-15, unified with RetroDOS/RetroClab98): dark theme
 * (bg #12141C, panel #181C26, gold #F0C85A), left game list / right
 * Info\<CODE>.jpg cover + title + detail, Chinese title first (game
 * codes hidden in the menu), larger Microsoft JhengHei UI fonts,
 * F1 help / F2 settings in matching dark windows (Esc/F1/F2 close).
 * Cover JPEGs are decoded with the system GDI+ flat API (no assets).
 *
 * Menu UX P0+P1 + F3 language (2026-12-15): F3 cycles zh-TW/en/ja,
 * writes Language= back at once and repaints (font family still applies
 * at next launch, said on screen and in F1; the F2 language row stays).
 * Last selection + scroll persist in the ini (LastGame=/LastScroll=).
 * Each row carries an honest status badge (playable / no media / not
 * ready, computed at scan from media+engine+BIOS+MT-32 ROM presence,
 * never greyed-out guessing) and a player-language second line
 * (year/company/MIDI/save); mount counts live in the detail small
 * print. Cover is about a third of the right pane; the detail leads
 * with three lines (can it start / music / special controls), the rest
 * is in F1. F2 rows are grouped (display/sound/controls) with a
 * changed-from-default mark. In-game F11 stays the guest XF1 key.
 *
 * Mount-info second window (2026-12-15): FD1/FD2/HDD1/HDD2/CD slots
 * with predicted Human68k letters (boot device always A:), FD/CD
 * eject/change through the engine IPC channel (127.0.0.1 ephemeral
 * port + token in a temp port file, --ipc-port-file), HDD status
 * only. F2 MountWindow checkbox for UI launches (default off);
 * no-UI direct launch defaults on; --mount-window /
 * --no-mount-window override either. The window lives in a child
 * copy of this exe (--mount-child, internal) so closing it never
 * touches the game. See MOUNT_WINDOW_zh-TW.md.
 *
 * Build (Windows exe, cross-compile):
 *   zig cc -target x86_64-windows-gnu -O2 -Wl,--subsystem,windows -o RetroX68K.exe \
 *       src/RetroX68K.c -luser32 -lgdi32 -lkernel32 -lgdiplus -lwinmm \
 *       -lws2_32 -lcomdlg32 -lshell32
 * Native self-test (scan + command building, no GUI):
 *   cc -O2 -o /tmp/retrox68k-test src/RetroX68K.c && /tmp/retrox68k-test <root>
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
#include <commdlg.h>  /* mount-window file picker */
#include <shellapi.h> /* CommandLineToArgvW */
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define RX_MAX_GAMES 128
#define RX_MAX_DISKS 16
#define RX_MAX_HDDS 2
#define RX_MAX_CDS 8
#define RX_MAX_UNSUPPORTED 4
#define RX_PATH 1024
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
    char machine[64];      /* x68000|super|xvi, passed as --machine */
    int bezel;             /* concept only, not passed to engine yet */
    int virtual_keyboard;  /* F2 default; per-game Info overrides, default off */
    int boot_warp;         /* legacy mirror of load_accel auto/boot */
    char load_accel[16];   /* off|auto|boot|manual (F2 載入加速) */
    char language[16];     /* zh-TW|en|ja (F2 語言) */
    char filter[24];       /* original | bilinear | pixelart | crt */
    /* CRT filter (SSF2T-style, Retro F2): scan/curve percent 0..100,
       mask/glow/vignette on/off. Defaults 60/30/on/on/on. */
    int crt_scan;
    int crt_curve;
    int crt_mask;
    int crt_glow;
    int crt_vignette;
    int mount_window;      /* F2 mount-info second window, default off in
                              UI mode; no-UI direct launch defaults on
                              unless --no-mount-window */
    char host_dir[RX_PATH]; /* global HostDir= fallback path, "" = unset */
    char host_dir_mode[16]; /* readonly (default) | readwrite, F2 dropdown */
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
    char cds[RX_MAX_CDS][RX_PATH];     /* SUPER/XVI SCSI CD-ROM, untested */
    int ncd;
    char unsupported[RX_MAX_UNSUPPORTED][RX_PATH]; /* e.g. PC-98 .hdi */
    int nunsupported;
    char machine[64];      /* per-game override, "" = use global */
    char midi_device[128]; /* per-game override, "" = use global */
    char midi_mode[16];    /* per-game MidiMode= external|mt32|off|internal, "" = global */
    char joypad[16];       /* per-game Joypad= md6|2button, "" = engine default */
    int mouse_capture;     /* -1 = built-in default, 0/1 = Info MouseCapture= */
    int virtual_keyboard;  /* -1 = use F2 global, 0/1 = Info override */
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
    char host_dir[RX_PATH];  /* Info HostDir= fixed folder, "" = unset */
    char host_dir_mode[16];  /* Info HostDirMode= override, "" = global */
    char year[16];           /* Info Year=, built-in for known titles */
    char company[64];        /* Info Company=/Publisher=, built-in ditto */
    int has_save;            /* saves\<CODE>\ holds save data (scan) */
    int status;              /* RX_ST_* badge, computed at scan time */
    int status_reason;       /* RX_SR_* why not playable, for next step */
} RxGame;
/* Status badge (P0): playable only when media exists AND the engine,
   BIOS set and (in mt32 mode) MT-32 ROMs are all present, so the badge
   never promises a launch the gates would refuse. */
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
    /* Recognise common HDD containers only to warn instead of silently
       treating them as floppies. .hdi/.nhd/.thd are PC-98 SASI/IDE;
       .h0-.h4 are raw SCSI containers for other families in neetan. */
    static const char *exts[] = {".hdi", ".nhd", ".thd", ".hdd", ".hds",
                                 ".h0", ".h1", ".h2", ".h3", ".h4", NULL};
    return rx_has_ext(name, exts);
}
static int rx_is_cd_ext(const char *name) {
    static const char *exts[] = {".cue", ".ccd", ".iso", NULL};
    return rx_has_ext(name, exts);
}
static int rx_is_media_ext(const char *name) {
    return rx_is_floppy_ext(name) || rx_is_hdd_ext(name) ||
           rx_is_cd_ext(name) || rx_is_unsupported_hdd_ext(name);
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
   off / auto = black-screen warp any time / boot = black-screen warp
   only in the first minutes (the old 開機加速, Dracula default) /
   manual = hold Tab to fast-forward. Warp mutes audio+MIDI. */
static const char *rx_load_accel_canonical(const char *v) {
    if (rx_ieq(v, "auto")) return "auto";
    if (rx_ieq(v, "boot") || rx_ieq(v, "on")) return "boot";
    if (rx_ieq(v, "manual") || rx_ieq(v, "tab")) return "manual";
    return "off";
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
   Fills boot ("fd1"/"hdd1"/"none") and paths[5] in FD1/FD2/HDD1/
   HDD2/CD order. Returns 1 on a well-formed ok reply. */
static int rx_parse_ipc_status(char *line, char *boot, size_t boot_cap,
                               char paths[5][RX_PATH]) {
    static const char *const keys[5] = {"fd1", "fd2", "hdd1", "hdd2", "cd"};
    char *fields[13];
    int n = 0;
    char *p = line;
    while (n < 13) {
        fields[n++] = p;
        char *tab = strchr(p, '\t');
        if (!tab) break;
        *tab = 0;
        p = tab + 1;
    }
    if (n != 13 || strcmp(fields[0], "ok") || strcmp(fields[1], "boot"))
        return 0;
    for (int i = 0; i < 5; i++)
        if (strcmp(fields[3 + i * 2], keys[i])) return 0;
    rx_copy(boot, boot_cap, fields[2]);
    for (int i = 0; i < 5; i++)
        rx_copy(paths[i], RX_PATH, fields[4 + i * 2]);
    return 1;
}
static void rx_settings_default(RxSettings *s) {
    rx_copy(s->midi_device, sizeof s->midi_device, "USB MIDI");
    rx_copy(s->midi_in_device, sizeof s->midi_in_device, "None");
    rx_copy(s->midi_mode, sizeof s->midi_mode, "external");
    rx_copy(s->machine, sizeof s->machine, "x68000");
    s->bezel = 0;
    s->virtual_keyboard = 0; /* default off */
    s->boot_warp = 0;        /* default off; Dracula built-in boot */
    rx_copy(s->load_accel, sizeof s->load_accel, "off");
    rx_copy(s->language, sizeof s->language, "zh-TW");
    rx_copy(s->filter, sizeof s->filter, "crt");
    s->crt_scan = 60;
    s->crt_curve = 30;
    s->crt_mask = 1;
    s->crt_glow = 1;
    s->crt_vignette = 1;
    s->mount_window = 0; /* UI launch: F2 opt-in; direct launch: on */
    s->host_dir[0] = 0;
    rx_copy(s->host_dir_mode, sizeof s->host_dir_mode, "readonly");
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
    if (rx_ini_get(path, "Machine", v, sizeof v) && v[0])
        rx_copy(s->machine, sizeof s->machine, v);
    if (rx_ini_get(path, "Bezel", v, sizeof v))
        s->bezel = (v[0] == '1' || rx_ieq(v, "on") || rx_ieq(v, "true"));
    if (rx_ini_get(path, "VirtualKeyboard", v, sizeof v)) {
        int b = rx_parse_bool(v);
        if (b >= 0) s->virtual_keyboard = b;
    }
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
    {
        char hv[RX_PATH];
        if (rx_ini_get(path, "HostDir", hv, sizeof hv) && hv[0])
            rx_copy(s->host_dir, sizeof s->host_dir, hv);
    }
    if (rx_ini_get(path, "HostDirMode", v, sizeof v) && v[0])
        rx_copy(s->host_dir_mode, sizeof s->host_dir_mode, v);
    if (rx_ini_get(path, "LastGame", v, sizeof v) && v[0])
        rx_copy(s->last_game, sizeof s->last_game, v);
    if (rx_ini_get(path, "LastScroll", v, sizeof v) && v[0]) {
        int n = atoi(v);
        s->last_scroll = n > 0 ? n : 0;
    }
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
        "Bezel=%d\n"
        "VirtualKeyboard=%s\n"
        "LoadAccel=%s\n"
        "BootWarp=%s\n"
        "Language=%s\n"
        "Filter=%s\n"
        "CrtScan=%d\n"
        "CrtCurve=%d\n"
        "CrtMask=%s\n"
        "CrtGlow=%s\n"
        "CrtVignette=%s\n"
        "MountWindow=%s\n"
        "%s%s\n"
        "HostDirMode=%s\n"
        "LastGame=%s\n"
        "LastScroll=%d\n",
        s->midi_mode, s->midi_device,
        s->midi_in_device[0] ? s->midi_in_device : "None",
        s->machine, s->bezel ? 1 : 0,
        s->virtual_keyboard ? "on" : "off",
        rx_load_accel_canonical(s->load_accel),
        (rx_ieq(s->load_accel, "auto") || rx_ieq(s->load_accel, "boot"))
            ? "on" : "off",
        rx_language_canonical(s->language),
        rx_filter_canonical(s->filter),
        s->crt_scan, s->crt_curve, s->crt_mask ? "on" : "off",
        s->crt_glow ? "on" : "off", s->crt_vignette ? "on" : "off",
        s->mount_window ? "on" : "off",
        /* HostDir path is user data typed in the ini, never in F2;
           keep it across F2 saves, or leave a commented example. */
        s->host_dir[0] ? "HostDir=" : ";HostDir=D:\\MDX",
        s->host_dir,
        rx_ieq(s->host_dir_mode, "readwrite") ? "readwrite" : "readonly",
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
                if (!g->hdd_present[i]) {
                    rx_copy(g->hdds[i], RX_PATH, path);
                    g->hdd_present[i] = 1;
                    g->nhdd++;
                    break;
                }
            }
        }
    } else if (rx_is_cd_ext(path)) {
        if (g->ncd < RX_MAX_CDS &&
            !rx_path_list_contains(g->cds, g->ncd, path))
            rx_copy(g->cds[g->ncd++], RX_PATH, path);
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
    if (!rx_is_hdd_ext(path)) {
        rx_add_media_path(g, path); /* records .hdi etc. as unsupported */
        return;
    }
    if (slot < 0 || slot >= RX_MAX_HDDS) return;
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
    /* HostDir owns HDD2 (saves\<CODE>\hostdir.hdf, built at launch);
       a folder rescan must never move a game .hdf into that slot or
       drop the HostDir image before it is built. */
    int hostdir_hdd2 = g->hdd_present[1] &&
        rx_ieq(rx_basename(g->hdds[1]), "hostdir.hdf");
    char keep[RX_PATH] = "";
    if (hostdir_hdd2) rx_copy(keep, sizeof keep, g->hdds[1]);
    int stale = g->nhdd == 0;
    for (int j = 0; j < RX_MAX_HDDS; j++) {
        if (hostdir_hdd2 && j == 1) continue;
        if (g->hdd_present[j] && !rx_file_exists(g->hdds[j])) stale = 1;
    }
    if (!stale) return;
    memset(g->hdds, 0, sizeof g->hdds);
    memset(g->hdd_present, 0, sizeof g->hdd_present);
    g->nhdd = 0;
    rx_scan_hdds(g);
    if (hostdir_hdd2) {
        if (!g->hdd_present[1]) g->nhdd++;
        rx_copy(g->hdds[1], RX_PATH, keep);
        g->hdd_present[1] = 1;
    }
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
/* HostDir helpers defined with the builder below. */
static int rx_hostdir_resolve(const RxGame *g, const RxSettings *s,
                              char *path, size_t cap,
                              char *mode, size_t modecap);
static void rx_hostdir_paths(const char *root, const RxGame *g,
                             char *image, size_t icap,
                             char *manifest, size_t mcap);
static const char *rx_effective_machine(const RxGame *g,
                                        const RxSettings *s);
static const char *rx_effective_midi_mode(const RxGame *g,
                                          const RxSettings *s);
static int rx_bios_report(const char *root, const char *machine,
                          char *out, size_t cap);
static int rx_mt32_report(const char *root, char *out, size_t cap);
/* saves\<CODE>\ holds anything besides the HostDir cache pair counts as
   save data (zip working copies keep in-image saves there too). */
struct RxSaveCtx { int found; };
static int rx_save_cb(const char *name, int is_dir, void *ctx) {
    (void)is_dir;
    struct RxSaveCtx *c = (struct RxSaveCtx *)ctx;
    if (!rx_ieq(name, "hostdir.hdf") &&
        !rx_ieq(name, "hostdir-manifest.txt"))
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
/* Honest badge, computed once per scan (paint never re-checks disks):
   no existing media -> 缺媒體; media but a launch gate would refuse
   (listed file gone / engine / BIOS / MT-32 ROMs) -> 未就緒 with the
   reason kept for the right-pane next step; otherwise 可玩. The
   HostDir HDD2 cache is built at launch, so its absence is not a
   missing file. */
static void rx_game_status(const char *root, RxGame *g,
                           const RxSettings *settings) {
    int present = 0, missing_file = 0;
    for (int j = 0; j < g->ndisk; j++)
        if (rx_file_exists(g->disks[j])) present = 1; else missing_file = 1;
    for (int j = 0; j < RX_MAX_HDDS; j++) {
        if (!g->hdd_present[j]) continue;
        if (j == 1 && rx_ieq(rx_basename(g->hdds[j]), "hostdir.hdf"))
            continue; /* built/refreshed at launch */
        if (rx_file_exists(g->hdds[j])) present = 1; else missing_file = 1;
    }
    for (int j = 0; j < g->ncd; j++)
        if (rx_file_exists(g->cds[j])) present = 1; else missing_file = 1;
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
        g->virtual_keyboard = -1;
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
        if (rx_ini_get(ini, "Machine", v, sizeof v))
            rx_copy(g->machine, sizeof g->machine, v);
        if (rx_ini_get(ini, "MidiDevice", v, sizeof v))
            rx_copy(g->midi_device, sizeof g->midi_device, v);
        if (rx_ini_get(ini, "MidiMode", v, sizeof v))
            rx_copy(g->midi_mode, sizeof g->midi_mode, v);
        if (rx_ini_get(ini, "Joypad", v, sizeof v))
            rx_copy(g->joypad, sizeof g->joypad, v);
        {
            char hv[RX_PATH];
            if (rx_ini_get(ini, "HostDir", hv, sizeof hv) && hv[0])
                rx_copy(g->host_dir, sizeof g->host_dir, hv);
        }
        if (rx_ini_get(ini, "HostDirMode", v, sizeof v) && v[0])
            rx_copy(g->host_dir_mode, sizeof g->host_dir_mode, v);
        if (rx_ini_get(ini, "VirtualKeyboard", v, sizeof v))
            g->virtual_keyboard = rx_parse_bool(v);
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
            if (rx_ieq(hv, "none") || rx_ieq(hv, "off")) { hdd_scan = 0; g->hdd_scan_disabled = 1; }
            else rx_add_explicit_hdd(g, hv, 0);
        }
        if (rx_ini_get(ini, "Hdd1", hv, sizeof hv) && hv[0]) {
            if (rx_ieq(hv, "none") || rx_ieq(hv, "off")) { hdd_scan = 0; g->hdd_scan_disabled = 1; }
            else rx_add_explicit_hdd(g, hv, 0);
        }
        if (rx_ini_get(ini, "Hdd2", hv, sizeof hv) && hv[0]) {
            if (rx_ieq(hv, "none") || rx_ieq(hv, "off")) { hdd_scan = 0; g->hdd_scan_disabled = 1; }
            else rx_add_explicit_hdd(g, hv, 1);
        }

        /* Cdrom= disc1.cue;disc2.iso reserves SUPER/XVI SCSI CD-ROM.
           It is passed only for SUPER/XVI and is not yet real-machine
           tested. Cdrom=none disables CD scanning. */
        int cd_scan = 1;
        if (rx_ini_get(ini, "Cdrom", hv, sizeof hv) && hv[0]) {
            if (rx_ieq(hv, "none") || rx_ieq(hv, "off")) {
                cd_scan = 0;
            } else {
                char *save = NULL;
                for (char *tok = strtok_r(hv, ";", &save); tok;
                     tok = strtok_r(NULL, ";", &save)) {
                    while (*tok == ' ' || *tok == '\t') tok++;
                    if (!*tok) continue;
                    char path[RX_PATH];
                    rx_resolve_media_path(g, tok, path, sizeof path);
                    rx_add_media_path(g, path);
                }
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
            qsort(names, d.n, 256, rx_cmp_str);
            for (int j = 0; j < d.n; j++) {
                char path[RX_PATH];
                rx_join(path, sizeof path, g->dir, names[j]);
                if (rx_is_cd_ext(path)) {
                    /* .ccd is explicit-only: its sibling .img would
                       otherwise be mistaken for a floppy during scan. */
                    if (cd_scan && !rx_has_ext(path, (const char *[]){".ccd", NULL}))
                        rx_add_media_path(g, path);
                } else if (rx_is_floppy_ext(path)) {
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
        /* HostDir owns HDD2: point it at the cached data-disk image
           (built/refreshed at launch) so detail + command preview show
           it even before the first build. An explicit Hdd2= loses to
           HostDir; the boot disk stays on HDD1. */
        {
            char hd_path[RX_PATH], hd_mode[16];
            if (rx_hostdir_resolve(g, settings, hd_path, sizeof hd_path,
                                   hd_mode, sizeof hd_mode)) {
                char image[RX_PATH];
                rx_hostdir_paths(root, g, image, sizeof image, NULL, 0);
                if (!g->hdd_present[1]) g->nhdd++;
                rx_copy(g->hdds[1], RX_PATH, image);
                g->hdd_present[1] = 1;
            }
        }
        rx_year_company_builtin(g);
        rx_game_status(root, g, settings);
        ng++;
    }
    return ng;
}


/* ---------- HostDir: fixed host folder -> SCSI Human68k data disk ----------
 * Chang's 130 MB MDX library (MMDSP) does not fit a SASI disk (engine
 * accepts only the fixed 10/20/40 MB SASI sizes), so a fixed host folder
 * is materialised as a SUPER/XVI SCSI .hdf data disk on HDD2:
 *
 *   Info\<CODE>.ini:  HostDir=D:\MDX        (fixed folder, user data)
 *                     HostDirMode=readonly  (default; or readwrite)
 *   RetroX68K.ini:    HostDir= / HostDirMode= are the global fallback
 *                     (F2 edits the mode; the path is never typed in F2).
 *                     The global path applies only to a game whose Info
 *                     opts in with HostDirMode= but no HostDir=, so the
 *                     folder is never forced onto unrelated games.
 *
 * The host folder itself is NEVER mounted and never written in readonly
 * mode. Before launch the folder is scanned (SHA-256 manifest in
 * saves\<CODE>\hostdir-manifest.txt); the cached image
 * saves\<CODE>\hostdir.hdf is rebuilt only when the folder changed (or
 * the guest wrote to the cache). Machine is forced to SUPER (XVI kept)
 * because only SUPER/XVI have the internal SCSI controller; note the
 * boot disk on HDD1 must then also be a SCSI-format .hdf (512-byte
 * sectors) or a Human68k system floppy -- a SASI boot HDF cannot boot
 * under SUPER/XVI. In readwrite mode the launcher waits for the engine
 * to exit and writes back only guest-changed/new files; an overwritten
 * host file is first backed up to <name>.bak-YYYYMMDD-HHMMSS, and guest
 * deletions are reported but never propagated.
 *
 * Image layout (512-byte sectors, at most 256 MiB, size a multiple of
 * 128 KiB as the engine's raw-flat SCSI loader requires):
 *   byte 2048        X68K partition table (16-byte header + entries,
 *                    big-endian; entry start/size in 1024-byte blocks,
 *                    per NetBSD x68k stand code)
 *   block 32         Human68k partition: boot sector with big-endian
 *                    BPB (nbyte/spc/nfat/reserved/root entries/total/
 *                    media/FAT sectors/huge), two FATs (big-endian
 *                    FAT16 entries, FAT[0]=0xF8FF as on Chang's SASI
 *                    disk), root directory, data clusters.
 *   Directory entries are the Human68k 32-byte form: 8.3 name, attr,
 *   zeroed 18-char extension bytes, little-endian time/date/cluster/
 *   size (matching the measured SASI disk). Filenames are converted
 *   UTF-8 -> Shift-JIS (CP932 on Windows) and mangled to unique 8.3
 *   names (~1, ~2 on truncation/collision); the manifest keeps the
 *   guest<->host mapping so writeback restores the original names.
 *
 * Honest boundary: the partition-table unit and BPB details follow the
 * measured SASI disk plus published Human68k/NetBSD structure notes,
 * but no SUPER/XVI ROM set is available in the build VM, so MMDSP
 * reading this disk is real-machine verification pending. The builder
 * self-test below builds an image, parses it back and compares every
 * file's contents, and exercises writeback with backups. */
#define RX_HD_SECTOR 512u
#define RX_HD_TABLE_OFF 2048u
#define RX_HD_PART_START_BLOCKS 32u /* 1024-byte blocks => byte 32768 */
#define RX_HD_MAX_IMAGE_BYTES (256ull * 1024ull * 1024ull)
#define RX_HD_MAX_ENTRIES 32768
#define RX_HD_MAX_DEPTH 16

typedef struct {
    char host_rel[RX_PATH];  /* UTF-8, '/' separated, "" never stored */
    char guest_rel[RX_PATH]; /* Shift-JIS 8.3 components, '/' separated */
    int is_dir;
    uint64_t size;
    int64_t mtime_sec;
    int64_t mtime_ticks; /* platform units, equality compare only */
    char sha256[65];     /* files only; "" for dirs */
    uint32_t first_cluster;
} RxHdEntry;

typedef struct {
    RxHdEntry *v;
    int n, cap;
} RxHdList;

static void rx_hd_report(char *report, size_t cap, const char *fmt, ...) {
    if (!report || !cap) return;
    size_t n = strlen(report);
    if (n >= cap - 1) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(report + n, cap - n, fmt, ap);
    va_end(ap);
}

/* --- SHA-256 (clean-room, FIPS 180-4) for the change manifest --- */
typedef struct {
    uint32_t h[8];
    uint64_t len;
    unsigned char buf[64];
    size_t buflen;
} RxSha256;
static const uint32_t rx_sha_k[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,
    0x923f82a4u,0xab1c5ed5u,0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,
    0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,0xe49b69c1u,0xefbe4786u,
    0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,
    0x06ca6351u,0x14292967u,0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,
    0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,0xa2bfe8a1u,0xa81a664bu,
    0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,
    0x5b9cca4fu,0x682e6ff3u,0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,
    0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u};
#define RX_ROR(x,n) (((x) >> (n)) | ((x) << (32 - (n))))
static void rx_sha_block(RxSha256 *s, const unsigned char *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i*4] << 24) | ((uint32_t)p[i*4+1] << 16) |
               ((uint32_t)p[i*4+2] << 8) | (uint32_t)p[i*4+3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = RX_ROR(w[i-15],7) ^ RX_ROR(w[i-15],18) ^ (w[i-15] >> 3);
        uint32_t s1 = RX_ROR(w[i-2],17) ^ RX_ROR(w[i-2],19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a=s->h[0],b=s->h[1],c=s->h[2],d=s->h[3],
             e=s->h[4],f=s->h[5],g=s->h[6],h=s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t s1 = RX_ROR(e,6) ^ RX_ROR(e,11) ^ RX_ROR(e,25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + s1 + ch + rx_sha_k[i] + w[i];
        uint32_t s0 = RX_ROR(a,2) ^ RX_ROR(a,13) ^ RX_ROR(a,22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + mj;
        h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }
    s->h[0]+=a; s->h[1]+=b; s->h[2]+=c; s->h[3]+=d;
    s->h[4]+=e; s->h[5]+=f; s->h[6]+=g; s->h[7]+=h;
}
static void rx_sha_init(RxSha256 *s) {
    static const uint32_t h0[8] = {0x6a09e667u,0xbb67ae85u,0x3c6ef372u,
        0xa54ff53au,0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u};
    memcpy(s->h, h0, sizeof h0);
    s->len = 0;
    s->buflen = 0;
}
static void rx_sha_update(RxSha256 *s, const void *data, size_t n) {
    const unsigned char *p = (const unsigned char *)data;
    s->len += n;
    while (n) {
        size_t take = 64 - s->buflen;
        if (take > n) take = n;
        memcpy(s->buf + s->buflen, p, take);
        s->buflen += take;
        p += take;
        n -= take;
        if (s->buflen == 64) { rx_sha_block(s, s->buf); s->buflen = 0; }
    }
}
static void rx_sha_final_hex(RxSha256 *s, char out[65]) {
    uint64_t bits = s->len * 8;
    unsigned char pad = 0x80;
    rx_sha_update(s, &pad, 1);
    pad = 0;
    while (s->buflen != 56) rx_sha_update(s, &pad, 1);
    unsigned char lb[8];
    for (int i = 0; i < 8; i++) lb[i] = (unsigned char)(bits >> (56 - i*8));
    /* Feed length without counting it: buflen is 56, block completes. */
    memcpy(s->buf + 56, lb, 8);
    rx_sha_block(s, s->buf);
    static const char hexd[] = "0123456789abcdef";
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 8; j++)
            out[i*8+j] = hexd[(s->h[i] >> (28 - j*4)) & 15];
    out[64] = 0;
}
static int rx_sha256_file(const char *path, char out[65]) {
    FILE *f = rx_fopen(path, "rb");
    if (!f) return 0;
    RxSha256 s;
    rx_sha_init(&s);
    unsigned char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) rx_sha_update(&s, buf, n);
    int ok = !ferror(f);
    fclose(f);
    if (ok) rx_sha_final_hex(&s, out);
    return ok;
}

/* --- platform stat with mtime (seconds + opaque ticks) --- */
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
static int rx_hd_fseek(FILE *f, uint64_t off) {
#ifdef _WIN32
    return _fseeki64(f, (int64_t)off, SEEK_SET) == 0;
#else
    return fseeko(f, (off_t)off, SEEK_SET) == 0;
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
static void rx_hd_localtime(int64_t sec, struct tm *tmv) {
    time_t t = (time_t)sec;
#ifdef _WIN32
    if (localtime_s(tmv, &t) != 0) memset(tmv, 0, sizeof *tmv);
#else
    if (!localtime_r(&t, tmv)) memset(tmv, 0, sizeof *tmv);
#endif
}

/* --- UTF-8 <-> Shift-JIS filename conversion ---
 * Windows uses CP932 (full kanji). The POSIX build (self-test only)
 * covers ASCII, halfwidth kana and the systematic hiragana/katakana
 * rows; other kanji become '?' and the 8.3 mangler keeps names unique,
 * with the manifest preserving the original host name. */
static int rx_hd_utf8_decode(const unsigned char *s, uint32_t *cp) {
    if (s[0] < 0x80) { *cp = s[0]; return 1; }
    if ((s[0] & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(s[0] & 0x1F) << 6) | (s[1] & 0x3F);
        return 2;
    }
    if ((s[0] & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 &&
        (s[2] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(s[0] & 0x0F) << 12) |
              ((uint32_t)(s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        return 3;
    }
    if ((s[0] & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 &&
        (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(s[0] & 0x07) << 18) |
              ((uint32_t)(s[1] & 0x3F) << 12) |
              ((uint32_t)(s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        return 4;
    }
    *cp = '?';
    return 1;
}
static int rx_hd_utf8_encode(uint32_t cp, char *out) {
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}
/* JIS X 0208 ku/ten (1..94) -> Shift-JIS pair. */
static void rx_hd_jis_to_sjis(int ku, int ten, unsigned char *o) {
    o[0] = (unsigned char)(((ku - 1) / 2) + (ku <= 62 ? 0x81 : 0xC1));
    if (ku & 1) o[1] = (unsigned char)(ten + 0x3F + (ten > 63 ? 1 : 0));
    else o[1] = (unsigned char)(ten + 0x9E);
}
static int rx_hd_sjis_to_jis(unsigned char l, unsigned char t,
                             int *ku, int *ten) {
    if (!((l >= 0x81 && l <= 0x9F) || (l >= 0xE0 && l <= 0xFC))) return 0;
    if (t < 0x40 || t > 0xFC || t == 0x7F) return 0;
    int base = (l <= 0x9F) ? (l - 0x81) * 2 + 1 : (l - 0xC1) * 2 + 1;
    if (t >= 0x9F) { *ku = base + 1; *ten = t - 0x9E; }
    else { *ku = base; *ten = t - 0x3F - (t > 0x7F ? 1 : 0); }
    return *ku >= 1 && *ku <= 94 && *ten >= 1 && *ten <= 94;
}
static void rx_hd_utf8_to_sjis(const char *in, char *out, size_t cap) {
    if (!cap) return;
    out[0] = 0;
#ifdef _WIN32
    wchar_t w[RX_PATH];
    rx_widen(in, w, RX_PATH);
    if (WideCharToMultiByte(932, 0, w, -1, out, (int)cap, NULL, NULL) > 0)
        return;
    out[0] = 0;
#endif
    size_t o = 0;
    const unsigned char *s = (const unsigned char *)in;
    while (*s && o + 2 < cap) {
        uint32_t cp;
        int n = rx_hd_utf8_decode(s, &cp);
        s += n;
        if (cp < 0x80) { out[o++] = (char)cp; continue; }
        if (cp >= 0xFF01 && cp <= 0xFF5E) {
            out[o++] = (char)(cp - 0xFEE0);
            continue;
        }
        if (cp >= 0xFF61 && cp <= 0xFF9F) {
            out[o++] = (char)(0xA1 + (cp - 0xFF61));
            continue;
        }
        int ku = 0, ten = 0;
        if (cp >= 0x3041 && cp <= 0x3093) { ku = 4; ten = (int)(cp - 0x3040); }
        else if (cp >= 0x30A1 && cp <= 0x30F6) { ku = 5; ten = (int)(cp - 0x30A0); }
        else if (cp == 0x30FC) { ku = 1; ten = 28; }
        if (ku) {
            unsigned char pair[2];
            rx_hd_jis_to_sjis(ku, ten, pair);
            out[o++] = (char)pair[0];
            out[o++] = (char)pair[1];
        } else {
            out[o++] = '?';
        }
    }
    out[o] = 0;
}
static void rx_hd_sjis_to_utf8(const char *in, char *out, size_t cap) {
    if (!cap) return;
    out[0] = 0;
#ifdef _WIN32
    wchar_t w[RX_PATH];
    if (MultiByteToWideChar(932, 0, in, -1, w, RX_PATH) > 0) {
        WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
        return;
    }
#endif
    size_t o = 0;
    const unsigned char *s = (const unsigned char *)in;
    while (*s && o + 4 < cap) {
        unsigned char c = *s;
        if (c < 0x80) { out[o++] = (char)c; s++; continue; }
        if (c >= 0xA1 && c <= 0xDF) {
            o += rx_hd_utf8_encode(0xFF61 + (c - 0xA1), out + o);
            s++;
            continue;
        }
        int ku, ten;
        if (s[1] && rx_hd_sjis_to_jis(c, s[1], &ku, &ten)) {
            uint32_t cp = 0;
            if (ku == 4 && ten <= 0x53) cp = 0x3040 + (uint32_t)ten;
            else if (ku == 5 && ten <= 0x56) cp = 0x30A0 + (uint32_t)ten;
            else if (ku == 1 && ten == 28) cp = 0x30FC;
            if (cp) {
                o += rx_hd_utf8_encode(cp, out + o);
                s += 2;
                continue;
            }
        }
        /* Unmapped pair: keep the raw bytes (POSIX filename bytes). */
        out[o++] = (char)c;
        s++;
        if (*s) { out[o++] = (char)*s; s++; }
    }
    out[o] = 0;
}

/* --- 8.3 mangling (Shift-JIS bytes in, "NAME.EXT" display out) --- */
static int rx_hd_sjis_lead(unsigned char c) {
    return (c >= 0x81 && c <= 0x9F) || (c >= 0xE0 && c <= 0xFC);
}
static int rx_hd_name_char_ok(unsigned char c) {
    if (c < 0x20 || c >= 0x7F) return c >= 0x80; /* SJIS bytes pass */
    return !strchr(" \"*+,./:;<=>?[\\]|", c);
}
/* Copy at most maxbytes of SJIS text, never splitting a pair, replacing
 * invalid bytes with '_'. Returns bytes written. */
static int rx_hd_sanitize(const char *in, int maxbytes, char *out) {
    int o = 0;
    const unsigned char *s = (const unsigned char *)in;
    while (*s && o < maxbytes) {
        if (rx_hd_sjis_lead(*s) && s[1]) {
            if (o + 2 > maxbytes) break;
            out[o++] = (char)*s++;
            out[o++] = (char)*s++;
        } else {
            out[o++] = rx_hd_name_char_ok(*s) ? (char)*s : '_';
            s++;
        }
    }
    out[o] = 0;
    return o;
}
static int rx_hd_is_reserved(const char *name) {
    static const char *const res[] = {"CON","PRN","AUX","NUL","COM1","COM2",
        "COM3","COM4","COM5","COM6","COM7","COM8","COM9","LPT1","LPT2",
        "LPT3","LPT4","LPT5","LPT6","LPT7","LPT8","LPT9",NULL};
    for (int i = 0; res[i]; i++) if (rx_ieq(name, res[i])) return 1;
    return 0;
}
/* Mangle one component. suffix 0 = plain truncation; suffix >=1 appends
 * ~suffix inside the 8-byte name field. */
static void rx_hd_mangle83(const char *sjis, int suffix, char *out,
                           size_t cap) {
    char base[RX_PATH], ext[RX_PATH];
    rx_copy(base, sizeof base, sjis);
    ext[0] = 0;
    char *dot = strrchr(base, '.');
    if (dot && dot != base) {
        rx_copy(ext, sizeof ext, dot + 1);
        *dot = 0;
    }
    /* Strip trailing dots/spaces in the base (Windows semantics). */
    size_t bl = strlen(base);
    while (bl && (base[bl-1] == '.' || base[bl-1] == ' ')) base[--bl] = 0;
    char sfx[16] = "";
    if (suffix > 0) snprintf(sfx, sizeof sfx, "~%d", suffix);
    int room = 8 - (int)strlen(sfx);
    if (room < 1) room = 1;
    char name[16], e[8];
    rx_hd_sanitize(base, room, name);
    if (!name[0]) rx_copy(name, sizeof name, "FILE");
    if (rx_hd_is_reserved(name) && !suffix) {
        char tmp[16];
        snprintf(tmp, sizeof tmp, "%.7s_", name);
        rx_copy(name, sizeof name, tmp);
    }
    rx_hd_sanitize(ext, 3, e);
    if (e[0]) snprintf(out, cap, "%s%s.%s", name, sfx, e);
    else snprintf(out, cap, "%s%s", name, sfx);
}
static int rx_hd_needs_suffix(const char *sjis) {
    /* True when plain 8.3 truncation loses information. */
    char base[RX_PATH], ext[RX_PATH];
    rx_copy(base, sizeof base, sjis);
    ext[0] = 0;
    char *dot = strrchr(base, '.');
    if (dot && dot != base) { rx_copy(ext, sizeof ext, dot + 1); *dot = 0; }
    char name[16], e[8];
    int nb = rx_hd_sanitize(base, 8, name);
    int eb = rx_hd_sanitize(ext, 3, e);
    if ((int)strlen(base) > nb) return 1;
    if ((int)strlen(ext) > eb) return 1;
    /* Sanitising changed a byte (invalid char / '?'). */
    if (strncmp(base, name, strlen(name)) != 0) return 1;
    if (strncmp(ext, e, strlen(e)) != 0) return 1;
    return 0;
}

/* --- entry list --- */
static int rx_hd_list_push(RxHdList *l, const RxHdEntry *e) {
    if (l->n >= RX_HD_MAX_ENTRIES) return 0;
    if (l->n == l->cap) {
        int ncap = l->cap ? l->cap * 2 : 256;
        RxHdEntry *nv = (RxHdEntry *)realloc(l->v,
                                             (size_t)ncap * sizeof *nv);
        if (!nv) return 0;
        l->v = nv;
        l->cap = ncap;
    }
    l->v[l->n++] = *e;
    return 1;
}
static void rx_hd_list_free(RxHdList *l) {
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}
static int rx_hd_cmp_entry(const void *a, const void *b) {
    return strcmp(((const RxHdEntry *)a)->host_rel,
                  ((const RxHdEntry *)b)->host_rel);
}
static const RxHdEntry *rx_hd_find_host(const RxHdList *l, const char *rel) {
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->v[i].host_rel, rel)) return &l->v[i];
    return NULL;
}
static const RxHdEntry *rx_hd_find_guest(const RxHdList *l, const char *rel) {
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->v[i].guest_rel, rel)) return &l->v[i];
    return NULL;
}

/* --- host folder scan --- */
struct RxHdScan {
    char root[RX_PATH];
    char rel[RX_PATH]; /* current dir, "" = root, '/' separated */
    int depth;
    RxHdList *out;
    const RxHdList *old; /* hash reuse when size+mtime unchanged */
    char *err;
    size_t errcap;
    int failed;
};
static int rx_hd_scan_cb(const char *name, int is_dir, void *ctx);
static void rx_hd_scan_dir(struct RxHdScan *sc) {
    char dir[RX_PATH];
    if (sc->rel[0]) {
        char relw[RX_PATH];
        rx_copy(relw, sizeof relw, sc->rel);
        for (char *p = relw; *p; p++) if (*p == '/') *p = '\\';
        rx_join(dir, sizeof dir, sc->root, relw);
    } else {
        rx_copy(dir, sizeof dir, sc->root);
    }
    if (!rx_list_dir(dir, rx_hd_scan_cb, sc) && !sc->failed) {
        /* Empty dir lists zero entries; only a missing root is an error,
         * checked by the caller before scanning. */
    }
}
static int rx_hd_skip_name(const char *name) {
    if (rx_ieq(name, "desktop.ini") || rx_ieq(name, "Thumbs.db")) return 1;
    /* Our own writeback backups: <name>.bak-YYYYMMDD-HHMMSS[-n] */
    const char *b = strstr(name, ".bak-");
    if (b && strlen(b) >= 20) {
        int digits = 1;
        for (int i = 5; i < 13; i++) if (!isdigit((unsigned char)b[i])) digits = 0;
        if (digits && b[13] == '-') return 1;
    }
    return 0;
}
static int rx_hd_scan_cb(const char *name, int is_dir, void *ctx) {
    struct RxHdScan *sc = (struct RxHdScan *)ctx;
    if (sc->failed) return 0;
    if (rx_hd_skip_name(name)) return 1;
    char rel[RX_PATH];
    if (sc->rel[0]) snprintf(rel, sizeof rel, "%s/%s", sc->rel, name);
    else rx_copy(rel, sizeof rel, name);
    char full[RX_PATH], relw[RX_PATH];
    rx_copy(relw, sizeof relw, rel);
    for (char *p = relw; *p; p++) if (*p == '/') *p = '\\';
    rx_join(full, sizeof full, sc->root, relw);
#ifdef _WIN32
    {
        wchar_t w[RX_PATH];
        rx_widen(full, w, RX_PATH);
        DWORD attr = GetFileAttributesW(w);
        if (attr != INVALID_FILE_ATTRIBUTES &&
            (attr & FILE_ATTRIBUTE_REPARSE_POINT))
            return 1; /* never follow junctions/symlinks out of HostDir */
    }
#else
    {
        char np[RX_PATH];
        rx_copy(np, sizeof np, full);
        rx_native(np);
        struct stat lst;
        if (lstat(np, &lst) == 0 && S_ISLNK(lst.st_mode)) return 1;
    }
#endif
    RxHdEntry e;
    memset(&e, 0, sizeof e);
    rx_copy(e.host_rel, sizeof e.host_rel, rel);
    e.is_dir = is_dir;
    if (!rx_hd_stat(full, &e.size, &e.is_dir, &e.mtime_sec,
                    &e.mtime_ticks)) {
        snprintf(sc->err, sc->errcap, "HostDir: cannot stat %s\n", full);
        sc->failed = 1;
        return 0;
    }
    if (!e.is_dir) {
        const RxHdEntry *old = sc->old ? rx_hd_find_host(sc->old, rel) : NULL;
        if (old && !old->is_dir && old->size == e.size &&
            old->mtime_ticks == e.mtime_ticks && old->sha256[0]) {
            rx_copy(e.sha256, sizeof e.sha256, old->sha256);
        } else if (!rx_sha256_file(full, e.sha256)) {
            snprintf(sc->err, sc->errcap, "HostDir: cannot read %s\n", full);
            sc->failed = 1;
            return 0;
        }
    }
    if (!rx_hd_list_push(sc->out, &e)) {
        snprintf(sc->err, sc->errcap,
                 "HostDir: too many files (limit %d)\n", RX_HD_MAX_ENTRIES);
        sc->failed = 1;
        return 0;
    }
    if (e.is_dir) {
        if (sc->depth >= RX_HD_MAX_DEPTH) {
            snprintf(sc->err, sc->errcap,
                     "HostDir: folders nested too deep at %s\n", rel);
            sc->failed = 1;
            return 0;
        }
        char saved[RX_PATH];
        rx_copy(saved, sizeof saved, sc->rel);
        rx_copy(sc->rel, sizeof sc->rel, rel);
        sc->depth++;
        rx_hd_scan_dir(sc);
        sc->depth--;
        rx_copy(sc->rel, sizeof sc->rel, saved);
    }
    return 1;
}
/* Assign unique guest 8.3 paths. Entries must be sorted by host_rel so
 * parents precede children. */
static int rx_hd_assign_guest_names(RxHdList *l, char *err, size_t errcap) {
    for (int i = 0; i < l->n; i++) {
        RxHdEntry *e = &l->v[i];
        const char *slash = strrchr(e->host_rel, '/');
        const char *comp = slash ? slash + 1 : e->host_rel;
        char parent_guest[RX_PATH] = "";
        if (slash) {
            char parent_host[RX_PATH];
            size_t plen = (size_t)(slash - e->host_rel);
            if (plen >= sizeof parent_host) plen = sizeof parent_host - 1;
            memcpy(parent_host, e->host_rel, plen);
            parent_host[plen] = 0;
            const RxHdEntry *p = rx_hd_find_host(l, parent_host);
            if (!p || !p->guest_rel[0]) {
                snprintf(err, errcap, "HostDir: internal parent missing %s\n",
                         parent_host);
                return 0;
            }
            rx_copy(parent_guest, sizeof parent_guest, p->guest_rel);
        }
        char sjis[RX_PATH];
        rx_hd_utf8_to_sjis(comp, sjis, sizeof sjis);
        int suffix = rx_hd_needs_suffix(sjis) ? 1 : 0;
        for (;;) {
            char comp83[32];
            rx_hd_mangle83(sjis, suffix, comp83, sizeof comp83);
            if (parent_guest[0])
                snprintf(e->guest_rel, sizeof e->guest_rel, "%s/%s",
                         parent_guest, comp83);
            else
                rx_copy(e->guest_rel, sizeof e->guest_rel, comp83);
            int clash = 0;
            for (int j = 0; j < i; j++)
                if (rx_ieq(l->v[j].guest_rel, e->guest_rel)) { clash = 1; break; }
            if (!clash) break;
            suffix++;
            if (suffix > 9999) {
                snprintf(err, errcap, "HostDir: cannot name %s\n",
                         e->host_rel);
                return 0;
            }
        }
    }
    return 1;
}
static int rx_hd_scan(const char *root, const RxHdList *old, RxHdList *out,
                      char *err, size_t errcap) {
    memset(out, 0, sizeof *out);
    struct RxHdScan sc;
    memset(&sc, 0, sizeof sc);
    rx_copy(sc.root, sizeof sc.root, root);
    sc.out = out;
    sc.old = old;
    sc.err = err;
    sc.errcap = errcap;
    rx_hd_scan_dir(&sc);
    if (sc.failed) { rx_hd_list_free(out); return 0; }
    qsort(out->v, (size_t)out->n, sizeof(RxHdEntry), rx_hd_cmp_entry);
    if (!rx_hd_assign_guest_names(out, err, errcap)) {
        rx_hd_list_free(out);
        return 0;
    }
    return 1;
}

/* --- manifest --- */
typedef struct {
    char host_dir[RX_PATH];
    char mode[16];
    uint64_t image_size;
    int64_t image_mtime_ticks;
    RxHdList entries;
    int loaded;
} RxHdManifest;
static void rx_hd_escape(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (const char *s = in; *s && o + 2 < cap; s++) {
        if (*s == '\\' || *s == '\t' || *s == '\n' || *s == '\r') {
            out[o++] = '\\';
            out[o++] = *s == '\\' ? '\\' : *s == '\t' ? 't' :
                       *s == '\n' ? 'n' : 'r';
        } else out[o++] = *s;
    }
    out[o] = 0;
}
static void rx_hd_unescape(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (const char *s = in; *s && o + 1 < cap; s++) {
        if (*s == '\\' && s[1]) {
            s++;
            out[o++] = *s == 't' ? '\t' : *s == 'n' ? '\n' :
                       *s == 'r' ? '\r' : *s;
        } else out[o++] = *s;
    }
    out[o] = 0;
}
static int rx_hd_manifest_save(const char *path, const char *host_dir,
                               const char *mode, uint64_t image_size,
                               int64_t image_mtime_ticks,
                               const RxHdList *entries) {
    char tmp[RX_PATH];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = rx_fopen(tmp, "wb");
    if (!f) return 0;
    char esc[RX_PATH * 2];
    rx_hd_escape(host_dir, esc, sizeof esc);
    fprintf(f, "# RetroX68K HostDir manifest v1\n");
    fprintf(f, "host_dir=%s\nmode=%s\nimage_size=%llu\nimage_mtime=%lld\n",
            esc, mode, (unsigned long long)image_size,
            (long long)image_mtime_ticks);
    for (int i = 0; i < entries->n; i++) {
        const RxHdEntry *e = &entries->v[i];
        rx_hd_escape(e->host_rel, esc, sizeof esc);
        fprintf(f, "entry\t%s\t%llu\t%lld\t%s\t%s\t%s\n",
                e->is_dir ? "dir" : "file",
                (unsigned long long)e->size, (long long)e->mtime_ticks,
                e->sha256[0] ? e->sha256 : "-",
                e->guest_rel, esc);
    }
    int ok = fclose(f) == 0;
    if (ok) ok = rx_hd_replace_file(tmp, path);
    if (!ok) rx_remove_file(tmp);
    return ok;
}
static int rx_hd_manifest_load(const char *path, RxHdManifest *m) {
    memset(m, 0, sizeof *m);
    FILE *f = rx_fopen(path, "rb");
    if (!f) return 0;
    char line[RX_PATH * 3];
    while (fgets(line, sizeof line, f)) {
        size_t ln = strlen(line);
        while (ln && (line[ln-1] == '\n' || line[ln-1] == '\r'))
            line[--ln] = 0;
        if (!strncmp(line, "host_dir=", 9)) {
            rx_hd_unescape(line + 9, m->host_dir, sizeof m->host_dir);
        } else if (!strncmp(line, "mode=", 5)) {
            rx_copy(m->mode, sizeof m->mode, line + 5);
        } else if (!strncmp(line, "image_size=", 11)) {
            m->image_size = strtoull(line + 11, NULL, 10);
        } else if (!strncmp(line, "image_mtime=", 12)) {
            m->image_mtime_ticks = strtoll(line + 12, NULL, 10);
        } else if (!strncmp(line, "entry\t", 6)) {
            /* entry \t dir|file \t size \t mtime \t sha \t guest \t host */
            char *fields[7];
            int nf = 0;
            char *p = line;
            fields[nf++] = p;
            while (*p && nf < 7) {
                if (*p == '\t') { *p = 0; fields[nf++] = p + 1; }
                p++;
            }
            if (nf != 7) continue;
            RxHdEntry e;
            memset(&e, 0, sizeof e);
            e.is_dir = !strcmp(fields[1], "dir");
            e.size = strtoull(fields[2], NULL, 10);
            e.mtime_ticks = strtoll(fields[3], NULL, 10);
            if (strcmp(fields[4], "-"))
                rx_copy(e.sha256, sizeof e.sha256, fields[4]);
            rx_copy(e.guest_rel, sizeof e.guest_rel, fields[5]);
            rx_hd_unescape(fields[6], e.host_rel, sizeof e.host_rel);
            if (!rx_hd_list_push(&m->entries, &e)) break;
        }
    }
    fclose(f);
    m->loaded = 1;
    return 1;
}
static int rx_hd_entries_equal(const RxHdList *a, const RxHdList *b) {
    if (a->n != b->n) return 0;
    for (int i = 0; i < a->n; i++) {
        const RxHdEntry *x = &a->v[i], *y = &b->v[i];
        if (strcmp(x->host_rel, y->host_rel) ||
            strcmp(x->guest_rel, y->guest_rel) ||
            x->is_dir != y->is_dir || x->size != y->size ||
            strcmp(x->sha256, y->sha256))
            return 0;
    }
    return 1;
}

/* --- image layout + builder --- */
typedef struct {
    int spc;            /* sectors per cluster (512-byte sectors) */
    int nfsect;         /* sectors per FAT */
    int root_entries;
    uint32_t part_sectors;
    uint32_t clusters;  /* data clusters available */
    uint64_t image_bytes;
    uint32_t boot_off;  /* byte offsets in image */
    uint32_t fat_off, root_off, data_off;
} RxHdLayout;
static uint32_t rx_hd_dir_children(const RxHdList *l, const char *guest_dir) {
    uint32_t n = 0;
    size_t gl = strlen(guest_dir);
    for (int i = 0; i < l->n; i++) {
        const char *g = l->v[i].guest_rel;
        if (!gl) {
            if (!strchr(g, '/')) n++;
        } else if (!strncmp(g, guest_dir, gl) && g[gl] == '/' &&
                   !strchr(g + gl + 1, '/')) {
            n++;
        }
    }
    return n;
}
static int rx_hd_layout(const RxHdList *l, RxHdLayout *lay,
                        char *err, size_t errcap) {
    uint32_t root_children = rx_hd_dir_children(l, "");
    int root_entries = 512;
    while (root_entries < (int)root_children && root_entries < 8192)
        root_entries *= 2;
    if ((int)root_children > root_entries) {
        snprintf(err, errcap,
                 "HostDir: %u files in the folder root exceed the %d-entry "
                 "root directory; split them into subfolders.\n",
                 root_children, root_entries);
        return 0;
    }
    uint64_t content_bytes = 0;
    for (int i = 0; i < l->n; i++)
        if (!l->v[i].is_dir) content_bytes += l->v[i].size;
    static const int spcs[] = {2, 4, 8, 16, 32, 64};
    for (size_t si = 0; si < sizeof spcs / sizeof spcs[0]; si++) {
        int spc = spcs[si];
        uint32_t cluster_bytes = (uint32_t)spc * RX_HD_SECTOR;
        uint64_t need = 0;
        for (int i = 0; i < l->n; i++) {
            const RxHdEntry *e = &l->v[i];
            if (e->is_dir) {
                uint32_t kids = rx_hd_dir_children(l, e->guest_rel) + 2;
                uint32_t per = cluster_bytes / 32;
                need += (kids + per - 1) / per;
            } else if (e->size) {
                need += (e->size + cluster_bytes - 1) / cluster_bytes;
            }
        }
        /* Guest write headroom: max(16 MiB, content/8), shrunk to fit. */
        uint64_t head = content_bytes / 8;
        if (head < 16ull * 1024 * 1024) head = 16ull * 1024 * 1024;
        uint64_t want = need + head / cluster_bytes;
        for (int shrink = 0; shrink < 3; shrink++) {
            uint64_t clusters = want;
            if (clusters > 65524) clusters = 65524;
            if (clusters < need) break;
            uint32_t nfsect = (uint32_t)(((clusters + 2) * 2 +
                                          RX_HD_SECTOR - 1) / RX_HD_SECTOR);
            if (nfsect > 255) break; /* BPB nfsect is one byte */
            uint32_t root_sectors = (uint32_t)root_entries * 32 / RX_HD_SECTOR;
            uint64_t part_sectors = 1 + 2ull * nfsect + root_sectors +
                                    clusters * (uint64_t)spc;
            uint64_t image = (uint64_t)RX_HD_PART_START_BLOCKS * 1024 +
                             part_sectors * RX_HD_SECTOR;
            image = (image + 131071) & ~131071ull; /* 128 KiB multiple */
            if (image > RX_HD_MAX_IMAGE_BYTES) {
                if (want > need) { want = need; continue; }
                break;
            }
            /* Recompute clusters from the rounded image size so the
             * partition fills the image exactly. */
            uint64_t avail_sectors =
                (image - (uint64_t)RX_HD_PART_START_BLOCKS * 1024) /
                RX_HD_SECTOR;
            clusters = (avail_sectors - 1 - 2ull * nfsect - root_sectors) /
                       (uint64_t)spc;
            if (clusters > 65524) clusters = 65524;
            if (clusters < need) break;
            nfsect = (uint32_t)(((clusters + 2) * 2 + RX_HD_SECTOR - 1) /
                                RX_HD_SECTOR);
            if (nfsect > 255) break;
            part_sectors = 1 + 2ull * nfsect + root_sectors +
                           clusters * (uint64_t)spc;
            image = (uint64_t)RX_HD_PART_START_BLOCKS * 1024 +
                    part_sectors * RX_HD_SECTOR;
            image = (image + 131071) & ~131071ull;
            if (image > RX_HD_MAX_IMAGE_BYTES) break;
            if (part_sectors & 1) { /* table size is in 1024B blocks */
                if (clusters <= need) break;
                clusters--;
                part_sectors -= (uint64_t)spc;
                image = (uint64_t)RX_HD_PART_START_BLOCKS * 1024 +
                        part_sectors * RX_HD_SECTOR;
                image = (image + 131071) & ~131071ull;
            }
            lay->spc = spc;
            lay->nfsect = (int)nfsect;
            lay->root_entries = root_entries;
            lay->part_sectors = (uint32_t)part_sectors;
            lay->clusters = (uint32_t)clusters;
            lay->image_bytes = image;
            lay->boot_off = RX_HD_PART_START_BLOCKS * 1024;
            lay->fat_off = lay->boot_off + RX_HD_SECTOR;
            lay->root_off = lay->fat_off + 2u * (uint32_t)nfsect * RX_HD_SECTOR;
            lay->data_off = lay->root_off +
                            (uint32_t)root_entries * 32;
            return 1;
        }
    }
    snprintf(err, errcap,
             "HostDir: folder content (%llu bytes) does not fit a 256 MiB "
             "Human68k FAT16 data disk.\n",
             (unsigned long long)content_bytes);
    return 0;
}
static void rx_hd_put_be16(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v >> 8);
    p[1] = (unsigned char)v;
}
static void rx_hd_put_be32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}
static void rx_hd_put_le16(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}
static void rx_hd_put_le32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}
static uint32_t rx_hd_get_be16(const unsigned char *p) {
    return ((uint32_t)p[0] << 8) | p[1];
}
static uint32_t rx_hd_get_be32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}
static uint32_t rx_hd_get_le16(const unsigned char *p) {
    return p[0] | ((uint32_t)p[1] << 8);
}
static uint32_t rx_hd_get_le32(const unsigned char *p) {
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
/* "NAME.EXT" display -> 11-byte directory name field. */
static void rx_hd_name11(const char *display, unsigned char out[11]) {
    memset(out, ' ', 11);
    const char *dot = strrchr(display, '.');
    size_t nl = dot ? (size_t)(dot - display) : strlen(display);
    if (nl > 8) nl = 8;
    memcpy(out, display, nl);
    if (dot) {
        size_t el = strlen(dot + 1);
        if (el > 3) el = 3;
        memcpy(out + 8, dot + 1, el);
    }
}
static void rx_hd_dir_entry(unsigned char ent[32], const char *display,
                            int is_dir, uint32_t cluster, uint64_t size,
                            int64_t mtime_sec) {
    memset(ent, 0, 32);
    rx_hd_name11(display, ent);
    ent[11] = is_dir ? 0x10 : 0x20;
    /* Bytes 12..21 (Human68k 18-char name extension) stay zero: plain
     * 8.3 names, as on the measured disk's injected files. */
    struct tm tmv;
    rx_hd_localtime(mtime_sec > 0 ? mtime_sec : 315532800, &tmv);
    int year = tmv.tm_year + 1900;
    if (year < 1980) { year = 1980; tmv.tm_mon = 0; tmv.tm_mday = 1; }
    if (year > 2107) year = 2107;
    uint32_t time_v = ((uint32_t)tmv.tm_hour << 11) |
                      ((uint32_t)tmv.tm_min << 5) |
                      ((uint32_t)tmv.tm_sec / 2);
    uint32_t date_v = ((uint32_t)(year - 1980) << 9) |
                      ((uint32_t)(tmv.tm_mon + 1) << 5) |
                      (uint32_t)tmv.tm_mday;
    rx_hd_put_le16(ent + 22, time_v);
    rx_hd_put_le16(ent + 24, date_v);
    rx_hd_put_le16(ent + 26, cluster);
    rx_hd_put_le32(ent + 28, is_dir ? 0 : (uint32_t)size);
}
static const char *rx_hd_component(const char *guest_rel) {
    const char *s = strrchr(guest_rel, '/');
    return s ? s + 1 : guest_rel;
}
static int rx_hd_write_at(FILE *f, uint64_t off, const void *buf, size_t n) {
    return rx_hd_fseek(f, off) && fwrite(buf, 1, n, f) == n;
}
/* Build the image at tmp_path from the scanned entries. Entries'
 * first_cluster fields are filled in. */
static int rx_hd_build_image(const char *host_root, RxHdList *l,
                             const RxHdLayout *lay, const char *tmp_path,
                             char *err, size_t errcap) {
    uint32_t cluster_bytes = (uint32_t)lay->spc * RX_HD_SECTOR;
    uint16_t *fat = (uint16_t *)calloc(lay->clusters + 2, sizeof(uint16_t));
    if (!fat) { snprintf(err, errcap, "HostDir: out of memory\n"); return 0; }
    fat[0] = 0xF8FF;
    fat[1] = 0xFFFF;
    uint32_t next_cluster = 2;
    /* Allocate clusters: directories first (their contents reference
     * child clusters, filled after all allocation), then files. */
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < l->n; i++) {
            RxHdEntry *e = &l->v[i];
            if ((pass == 0) != (e->is_dir != 0)) continue;
            uint32_t need;
            if (e->is_dir) {
                uint32_t kids = rx_hd_dir_children(l, e->guest_rel) + 2;
                uint32_t per = cluster_bytes / 32;
                need = (kids + per - 1) / per;
            } else {
                need = e->size
                    ? (uint32_t)((e->size + cluster_bytes - 1) / cluster_bytes)
                    : 0;
            }
            if (!need) { e->first_cluster = 0; continue; }
            if (next_cluster + need - 2 > lay->clusters) {
                snprintf(err, errcap, "HostDir: image layout overflow\n");
                free(fat);
                return 0;
            }
            e->first_cluster = next_cluster;
            for (uint32_t k = 0; k < need; k++) {
                fat[next_cluster] = (k + 1 < need)
                    ? (uint16_t)(next_cluster + 1) : 0xFFFF;
                next_cluster++;
            }
        }
    }
    FILE *f = rx_fopen(tmp_path, "wb");
    if (!f) {
        snprintf(err, errcap, "HostDir: cannot create %s\n", tmp_path);
        free(fat);
        return 0;
    }
    int ok = 1;
    /* Partition table at byte 2048. */
    {
        unsigned char tbl[512];
        memset(tbl, 0, sizeof tbl);
        memcpy(tbl, "X68K", 4);
        uint32_t total_blocks = (uint32_t)(lay->image_bytes / 1024);
        rx_hd_put_be32(tbl + 4, total_blocks - 1); /* parttotal */
        rx_hd_put_be32(tbl + 8, total_blocks);     /* diskblocks */
        rx_hd_put_be32(tbl + 12, total_blocks);    /* diskblocks2 */
        memcpy(tbl + 16, "Human68k", 8);
        rx_hd_put_be32(tbl + 24, RX_HD_PART_START_BLOCKS);
        rx_hd_put_be32(tbl + 28, lay->part_sectors / 2); /* 1024B blocks */
        ok = rx_hd_write_at(f, RX_HD_TABLE_OFF, tbl, sizeof tbl);
    }
    /* Partition boot sector with big-endian BPB. Data disk: the code
     * after the BPB is a halt loop, never a boot path. */
    if (ok) {
        unsigned char bs[512];
        memset(bs, 0, sizeof bs);
        bs[0] = 0x60; bs[1] = 0x20; /* bra.s +0x20 -> offset 0x22 */
        memcpy(bs + 2, "RetroX68K HD    ", 16);
        unsigned char *bpb = bs + 0x12;
        rx_hd_put_be16(bpb + 0, RX_HD_SECTOR);          /* nbyte */
        bpb[2] = (unsigned char)lay->spc;               /* nsector */
        bpb[3] = 2;                                     /* nfat */
        rx_hd_put_be16(bpb + 4, 1);                     /* nreserved */
        rx_hd_put_be16(bpb + 6, (uint32_t)lay->root_entries);
        if (lay->part_sectors <= 0xFFFF) {
            rx_hd_put_be16(bpb + 8, lay->part_sectors); /* nsize */
            rx_hd_put_be32(bpb + 12, 0);                /* huge */
        } else {
            rx_hd_put_be16(bpb + 8, 0);
            rx_hd_put_be32(bpb + 12, lay->part_sectors);
        }
        bpb[10] = 0xF8;                                 /* mdesc */
        bpb[11] = (unsigned char)lay->nfsect;           /* nfsect */
        bs[0x22] = 0x60; bs[0x23] = 0xFE;               /* bra.s self */
        ok = rx_hd_write_at(f, lay->boot_off, bs, sizeof bs);
    }
    /* Both FATs, big-endian entries. */
    if (ok) {
        size_t fat_bytes = (size_t)lay->nfsect * RX_HD_SECTOR;
        unsigned char *fatbuf = (unsigned char *)calloc(1, fat_bytes);
        if (!fatbuf) ok = 0;
        else {
            for (uint32_t i = 0; i < lay->clusters + 2; i++)
                rx_hd_put_be16(fatbuf + i * 2, fat[i]);
            ok = rx_hd_write_at(f, lay->fat_off, fatbuf, fat_bytes) &&
                 rx_hd_write_at(f, lay->fat_off + fat_bytes, fatbuf,
                                fat_bytes);
            free(fatbuf);
        }
    }
    /* Root directory. */
    if (ok) {
        size_t root_bytes = (size_t)lay->root_entries * 32;
        unsigned char *root = (unsigned char *)calloc(1, root_bytes);
        if (!root) ok = 0;
        else {
            int slot = 0;
            for (int i = 0; i < l->n && slot < lay->root_entries; i++) {
                if (strchr(l->v[i].guest_rel, '/')) continue;
                rx_hd_dir_entry(root + (size_t)slot * 32,
                                l->v[i].guest_rel, l->v[i].is_dir,
                                l->v[i].first_cluster, l->v[i].size,
                                l->v[i].mtime_sec);
                slot++;
            }
            ok = rx_hd_write_at(f, lay->root_off, root, root_bytes);
            free(root);
        }
    }
    /* Subdirectory clusters. */
    for (int i = 0; ok && i < l->n; i++) {
        RxHdEntry *e = &l->v[i];
        if (!e->is_dir || !e->first_cluster) continue;
        uint32_t kids = rx_hd_dir_children(l, e->guest_rel) + 2;
        uint32_t per = cluster_bytes / 32;
        uint32_t ncl = (kids + per - 1) / per;
        size_t dir_bytes = (size_t)ncl * cluster_bytes;
        unsigned char *dir = (unsigned char *)calloc(1, dir_bytes);
        if (!dir) { ok = 0; break; }
        /* Parent cluster (0 when the parent is the root). */
        uint32_t parent_cluster = 0;
        const char *slash = strrchr(e->guest_rel, '/');
        if (slash) {
            char pg[RX_PATH];
            size_t pl = (size_t)(slash - e->guest_rel);
            if (pl >= sizeof pg) pl = sizeof pg - 1;
            memcpy(pg, e->guest_rel, pl);
            pg[pl] = 0;
            const RxHdEntry *p = rx_hd_find_guest(l, pg);
            if (p) parent_cluster = p->first_cluster;
        }
        rx_hd_dir_entry(dir, ".", 1, e->first_cluster, 0, e->mtime_sec);
        rx_hd_dir_entry(dir + 32, "..", 1, parent_cluster, 0,
                        e->mtime_sec);
        /* '.'/'..' name fields: dots then spaces (sample disk form). */
        dir[0] = '.';
        memset(dir + 1, ' ', 10);
        dir[32] = '.';
        dir[33] = '.';
        memset(dir + 34, ' ', 9);
        int slot = 2;
        size_t gl = strlen(e->guest_rel);
        for (int j = 0; j < l->n; j++) {
            const char *g = l->v[j].guest_rel;
            if (strncmp(g, e->guest_rel, gl) || g[gl] != '/' ||
                strchr(g + gl + 1, '/'))
                continue;
            rx_hd_dir_entry(dir + (size_t)slot * 32,
                            rx_hd_component(g), l->v[j].is_dir,
                            l->v[j].first_cluster, l->v[j].size,
                            l->v[j].mtime_sec);
            slot++;
        }
        uint64_t off = (uint64_t)lay->data_off +
                       (uint64_t)(e->first_cluster - 2) * cluster_bytes;
        ok = rx_hd_write_at(f, off, dir, dir_bytes);
        free(dir);
    }
    /* File data, streamed; cluster tails stay zero via seeking. */
    for (int i = 0; ok && i < l->n; i++) {
        RxHdEntry *e = &l->v[i];
        if (e->is_dir || !e->size) continue;
        char full[RX_PATH], relw[RX_PATH];
        rx_copy(relw, sizeof relw, e->host_rel);
        for (char *p = relw; *p; p++) if (*p == '/') *p = '\\';
        rx_join(full, sizeof full, host_root, relw);
        FILE *in = rx_fopen(full, "rb");
        if (!in) {
            snprintf(err, errcap, "HostDir: cannot read %s\n", full);
            ok = 0;
            break;
        }
        uint64_t off = (uint64_t)lay->data_off +
                       (uint64_t)(e->first_cluster - 2) * cluster_bytes;
        ok = rx_hd_fseek(f, off);
        unsigned char buf[65536];
        uint64_t left = e->size;
        while (ok && left) {
            size_t want = left > sizeof buf ? sizeof buf : (size_t)left;
            size_t got = fread(buf, 1, want, in);
            if (!got) { ok = 0; break; }
            ok = fwrite(buf, 1, got, f) == got;
            left -= got;
        }
        fclose(in);
        if (!ok && !err[0])
            snprintf(err, errcap, "HostDir: write failed for %s\n", full);
    }
    /* Final size (sparse tail). */
    if (ok) {
        unsigned char zero = 0;
        ok = rx_hd_write_at(f, lay->image_bytes - 1, &zero, 1);
    }
    if (fclose(f) != 0) ok = 0;
    free(fat);
    if (!ok && !err[0])
        snprintf(err, errcap, "HostDir: cannot write image %s\n", tmp_path);
    return ok;
}

/* --- image parser (writeback + verification) --- */
typedef struct {
    RxHdLayout lay;
    uint16_t *fat;
    RxHdList entries; /* guest_rel set; host_rel empty */
} RxHdImage;
static int rx_hd_read_at(FILE *f, uint64_t off, void *buf, size_t n) {
    return rx_hd_fseek(f, off) && fread(buf, 1, n, f) == n;
}
static void rx_hd_display_name(const unsigned char ent[32], char *out,
                               size_t cap) {
    char name[24], ext[8];
    int nl = 0;
    for (int i = 0; i < 8 && ent[i] != ' '; i++) name[nl++] = (char)ent[i];
    /* Human68k 18-char extension bytes 12..21 extend the name. */
    for (int i = 12; i < 22 && ent[i] && ent[i] != ' '; i++)
        if (nl < 20) name[nl++] = (char)ent[i];
    name[nl] = 0;
    int el = 0;
    for (int i = 8; i < 11 && ent[i] != ' '; i++) ext[el++] = (char)ent[i];
    ext[el] = 0;
    if (el) snprintf(out, cap, "%s.%s", name, ext);
    else rx_copy(out, cap, name);
}
static int rx_hd_walk_dir(FILE *f, RxHdImage *img, const char *guest_dir,
                          uint32_t first_cluster, int depth,
                          char *err, size_t errcap);
static int rx_hd_walk_entries(FILE *f, RxHdImage *img,
                              const unsigned char *dirbuf, size_t dir_bytes,
                              const char *guest_dir, int depth,
                              char *err, size_t errcap) {
    for (size_t off = 0; off + 32 <= dir_bytes; off += 32) {
        const unsigned char *ent = dirbuf + off;
        if (ent[0] == 0x00) break;
        if (ent[0] == 0xE5) continue;
        if (ent[11] & 0x08) continue; /* volume label */
        char display[40];
        rx_hd_display_name(ent, display, sizeof display);
        if (!strcmp(display, ".") || !strcmp(display, "..")) continue;
        RxHdEntry e;
        memset(&e, 0, sizeof e);
        if (guest_dir[0])
            snprintf(e.guest_rel, sizeof e.guest_rel, "%s/%s",
                     guest_dir, display);
        else
            rx_copy(e.guest_rel, sizeof e.guest_rel, display);
        e.is_dir = (ent[11] & 0x10) != 0;
        e.first_cluster = rx_hd_get_le16(ent + 26);
        e.size = e.is_dir ? 0 : rx_hd_get_le32(ent + 28);
        if (!rx_hd_list_push(&img->entries, &e)) {
            snprintf(err, errcap, "HostDir: too many entries in image\n");
            return 0;
        }
        if (e.is_dir && e.first_cluster >= 2) {
            if (depth >= RX_HD_MAX_DEPTH) {
                snprintf(err, errcap, "HostDir: image folders too deep\n");
                return 0;
            }
            if (!rx_hd_walk_dir(f, img, e.guest_rel, e.first_cluster,
                                depth + 1, err, errcap))
                return 0;
        }
    }
    return 1;
}
static int rx_hd_walk_dir(FILE *f, RxHdImage *img, const char *guest_dir,
                          uint32_t first_cluster, int depth,
                          char *err, size_t errcap) {
    uint32_t cluster_bytes = (uint32_t)img->lay.spc * RX_HD_SECTOR;
    uint32_t cluster = first_cluster;
    uint32_t guard = 0;
    while (cluster >= 2 && cluster < img->lay.clusters + 2 &&
           cluster < 0xFFF8) {
        if (++guard > img->lay.clusters + 2) {
            snprintf(err, errcap, "HostDir: FAT chain loop in image\n");
            return 0;
        }
        unsigned char *buf = (unsigned char *)malloc(cluster_bytes);
        if (!buf) return 0;
        uint64_t off = (uint64_t)img->lay.data_off +
                       (uint64_t)(cluster - 2) * cluster_bytes;
        int ok = rx_hd_read_at(f, off, buf, cluster_bytes) &&
                 rx_hd_walk_entries(f, img, buf, cluster_bytes, guest_dir,
                                    depth, err, errcap);
        free(buf);
        if (!ok) return 0;
        cluster = img->fat[cluster];
    }
    return 1;
}
static int rx_hd_parse_image(const char *path, RxHdImage *img,
                             char *err, size_t errcap) {
    memset(img, 0, sizeof *img);
    FILE *f = rx_fopen(path, "rb");
    if (!f) {
        snprintf(err, errcap, "HostDir: cannot open image %s\n", path);
        return 0;
    }
    int ok = 0;
    unsigned char tbl[512], bs[512];
    if (!rx_hd_read_at(f, RX_HD_TABLE_OFF, tbl, sizeof tbl) ||
        memcmp(tbl, "X68K", 4) != 0) {
        snprintf(err, errcap,
                 "HostDir: image %s has no X68K partition table\n", path);
        goto done;
    }
    {
        uint32_t start_blocks = rx_hd_get_be32(tbl + 24);
        uint32_t size_blocks = rx_hd_get_be32(tbl + 28);
        if (!start_blocks || !size_blocks) {
            snprintf(err, errcap, "HostDir: image partition entry empty\n");
            goto done;
        }
        img->lay.boot_off = start_blocks * 1024;
        img->lay.part_sectors = size_blocks * 2;
    }
    if (!rx_hd_read_at(f, img->lay.boot_off, bs, sizeof bs)) {
        snprintf(err, errcap, "HostDir: cannot read partition boot sector\n");
        goto done;
    }
    {
        const unsigned char *bpb = bs + 0x12;
        uint32_t nbyte = rx_hd_get_be16(bpb);
        img->lay.spc = bpb[2];
        int nfat = bpb[3];
        uint32_t reserved = rx_hd_get_be16(bpb + 4);
        img->lay.root_entries = (int)rx_hd_get_be16(bpb + 6);
        uint32_t nsize = rx_hd_get_be16(bpb + 8);
        uint32_t huge = rx_hd_get_be32(bpb + 12);
        img->lay.nfsect = bpb[11];
        if (nbyte != RX_HD_SECTOR || !img->lay.spc || !nfat ||
            !img->lay.root_entries || !img->lay.nfsect) {
            snprintf(err, errcap,
                     "HostDir: image BPB not a 512-byte Human68k volume\n");
            goto done;
        }
        if (nsize) img->lay.part_sectors = nsize;
        else if (huge) img->lay.part_sectors = huge;
        uint32_t root_sectors =
            (uint32_t)img->lay.root_entries * 32 / RX_HD_SECTOR;
        img->lay.fat_off = img->lay.boot_off + reserved * RX_HD_SECTOR;
        img->lay.root_off = img->lay.fat_off +
            (uint32_t)nfat * (uint32_t)img->lay.nfsect * RX_HD_SECTOR;
        img->lay.data_off = img->lay.root_off + root_sectors * RX_HD_SECTOR;
        uint32_t data_sectors = img->lay.part_sectors -
            (reserved + (uint32_t)nfat * (uint32_t)img->lay.nfsect +
             root_sectors);
        img->lay.clusters = data_sectors / (uint32_t)img->lay.spc;
    }
    {
        size_t fat_bytes = (size_t)img->lay.nfsect * RX_HD_SECTOR;
        unsigned char *fatbuf = (unsigned char *)malloc(fat_bytes);
        img->fat = (uint16_t *)calloc(img->lay.clusters + 2,
                                      sizeof(uint16_t));
        if (!fatbuf || !img->fat ||
            !rx_hd_read_at(f, img->lay.fat_off, fatbuf, fat_bytes)) {
            snprintf(err, errcap, "HostDir: cannot read image FAT\n");
            free(fatbuf);
            goto done;
        }
        for (uint32_t i = 0; i < img->lay.clusters + 2 &&
                            (size_t)i * 2 + 1 < fat_bytes; i++)
            img->fat[i] = (uint16_t)rx_hd_get_be16(fatbuf + i * 2);
        free(fatbuf);
    }
    {
        size_t root_bytes = (size_t)img->lay.root_entries * 32;
        unsigned char *root = (unsigned char *)malloc(root_bytes);
        if (!root || !rx_hd_read_at(f, img->lay.root_off, root, root_bytes) ||
            !rx_hd_walk_entries(f, img, root, root_bytes, "", 0,
                                err, errcap)) {
            if (!err[0])
                snprintf(err, errcap, "HostDir: cannot read image root\n");
            free(root);
            goto done;
        }
        free(root);
    }
    ok = 1;
done:
    fclose(f);
    if (!ok) {
        free(img->fat);
        img->fat = NULL;
        rx_hd_list_free(&img->entries);
    }
    return ok;
}
static void rx_hd_image_free(RxHdImage *img) {
    free(img->fat);
    img->fat = NULL;
    rx_hd_list_free(&img->entries);
}
/* Stream one guest file through its FAT chain: to a hash, a FILE*, or
 * both. Returns bytes streamed, or -1 on error. */
static int64_t rx_hd_extract(FILE *imgf, const RxHdImage *img,
                             const RxHdEntry *e, FILE *out,
                             char sha_out[65]) {
    uint32_t cluster_bytes = (uint32_t)img->lay.spc * RX_HD_SECTOR;
    RxSha256 sha;
    rx_sha_init(&sha);
    uint64_t left = e->size;
    uint32_t cluster = e->first_cluster;
    uint32_t guard = 0;
    unsigned char *buf = (unsigned char *)malloc(cluster_bytes);
    if (!buf) return -1;
    while (left) {
        if (cluster < 2 || cluster >= img->lay.clusters + 2 ||
            cluster >= 0xFFF8 || ++guard > img->lay.clusters + 2) {
            free(buf);
            return -1;
        }
        uint64_t off = (uint64_t)img->lay.data_off +
                       (uint64_t)(cluster - 2) * cluster_bytes;
        if (!rx_hd_read_at(imgf, off, buf, cluster_bytes)) {
            free(buf);
            return -1;
        }
        size_t take = left > cluster_bytes ? cluster_bytes : (size_t)left;
        rx_sha_update(&sha, buf, take);
        if (out && fwrite(buf, 1, take, out) != take) {
            free(buf);
            return -1;
        }
        left -= take;
        cluster = img->fat[cluster];
    }
    free(buf);
    if (sha_out) rx_sha_final_hex(&sha, sha_out);
    return (int64_t)e->size;
}

/* --- writeback (readwrite mode only) --- */
static void rx_hd_backup_name(const char *path, char *out, size_t cap) {
    struct tm tmv;
    rx_hd_localtime((int64_t)time(NULL), &tmv);
    char stamp[32];
    snprintf(stamp, sizeof stamp, "%04d%02d%02d-%02d%02d%02d",
             tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
             tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    snprintf(out, cap, "%s.bak-%s", path, stamp);
    for (int i = 1; rx_file_exists(out) && i < 100; i++)
        snprintf(out, cap, "%s.bak-%s-%d", path, stamp, i);
}
/* Write guest changes back to the host folder. manifest entries are
 * updated in place for written files; the caller re-saves the manifest.
 * Returns 1 on success (report may still list skipped deletions). */
static int rx_hd_writeback(const char *host_root, const char *image_path,
                           RxHdList *manifest, char *report, size_t cap,
                           int *changed_out, int *deleted_out) {
    if (changed_out) *changed_out = 0;
    if (deleted_out) *deleted_out = 0;
    char err[512] = "";
    RxHdImage img;
    if (!rx_hd_parse_image(image_path, &img, err, sizeof err)) {
        rx_hd_report(report, cap, "%s", err);
        return 0;
    }
    FILE *imgf = rx_fopen(image_path, "rb");
    if (!imgf) {
        rx_hd_report(report, cap, "HostDir: cannot open image %s\n",
                     image_path);
        rx_hd_image_free(&img);
        return 0;
    }
    int ok = 1;
    for (int i = 0; i < img.entries.n; i++) {
        RxHdEntry *g = &img.entries.v[i];
        /* Map guest -> host via the manifest; guest-created entries get
         * their 8.3 name converted back to UTF-8. */
        RxHdEntry *m = NULL;
        for (int j = 0; j < manifest->n; j++)
            if (!strcmp(manifest->v[j].guest_rel, g->guest_rel)) {
                m = &manifest->v[j];
                break;
            }
        char host_rel[RX_PATH];
        if (m) {
            rx_copy(host_rel, sizeof host_rel, m->host_rel);
        } else {
            /* Convert each guest component SJIS -> UTF-8. */
            host_rel[0] = 0;
            char tmp[RX_PATH];
            rx_copy(tmp, sizeof tmp, g->guest_rel);
            char *save = NULL;
            for (char *tok = strtok_r(tmp, "/", &save); tok;
                 tok = strtok_r(NULL, "/", &save)) {
                char utf8[RX_PATH];
                rx_hd_sjis_to_utf8(tok, utf8, sizeof utf8);
                if (host_rel[0]) {
                    size_t n = strlen(host_rel);
                    snprintf(host_rel + n, sizeof host_rel - n, "/%s",
                             utf8);
                } else rx_copy(host_rel, sizeof host_rel, utf8);
            }
        }
        char full[RX_PATH], relw[RX_PATH];
        rx_copy(relw, sizeof relw, host_rel);
        for (char *p = relw; *p; p++) if (*p == '/') *p = '\\';
        rx_join(full, sizeof full, host_root, relw);
        if (g->is_dir) {
            if (!rx_dir_exists(full) && rx_mkdir_p(full)) {
                rx_hd_report(report, cap,
                             "HostDir writeback: new folder %s\n", host_rel);
                if (changed_out) (*changed_out)++;
                if (!m) {
                    RxHdEntry ne;
                    memset(&ne, 0, sizeof ne);
                    rx_copy(ne.host_rel, sizeof ne.host_rel, host_rel);
                    rx_copy(ne.guest_rel, sizeof ne.guest_rel, g->guest_rel);
                    ne.is_dir = 1;
                    rx_hd_list_push(manifest, &ne);
                }
            }
            continue;
        }
        char guest_sha[65] = "";
        if (rx_hd_extract(imgf, &img, g, NULL, guest_sha) < 0) {
            rx_hd_report(report, cap,
                         "HostDir writeback: cannot read guest %s\n",
                         g->guest_rel);
            ok = 0;
            continue;
        }
        if (m && !strcmp(m->sha256, guest_sha) && m->size == g->size)
            continue; /* guest did not change it */
        /* Ensure parent folder exists. */
        {
            char parent[RX_PATH];
            rx_copy(parent, sizeof parent, full);
            char *slash = strrchr(parent, '\\');
            if (!slash) slash = strrchr(parent, '/');
            if (slash && slash != parent) {
                *slash = 0;
                rx_mkdir_p(parent);
            }
        }
        /* Conflict check: host changed since the image was built. */
        int host_exists = rx_file_exists(full);
        char host_sha[65] = "";
        if (host_exists) rx_sha256_file(full, host_sha);
        if (host_exists && !strcmp(host_sha, guest_sha)) {
            /* Already identical (e.g. writeback ran before). */
            if (m) {
                rx_copy(m->sha256, sizeof m->sha256, guest_sha);
                m->size = g->size;
            }
            continue;
        }
        char tmp[RX_PATH];
        snprintf(tmp, sizeof tmp, "%s.retrox68k-tmp-%d", full,
#ifdef _WIN32
                 (int)GetCurrentProcessId()
#else
                 (int)getpid()
#endif
        );
        FILE *out = rx_fopen(tmp, "wb");
        int wrote = out && rx_hd_extract(imgf, &img, g, out, NULL) >= 0;
        if (out && fclose(out) != 0) wrote = 0;
        if (!wrote) {
            rx_remove_file(tmp);
            rx_hd_report(report, cap,
                         "HostDir writeback: cannot write %s\n", full);
            ok = 0;
            continue;
        }
        if (host_exists) {
            char bak[RX_PATH];
            rx_hd_backup_name(full, bak, sizeof bak);
            if (rx_hd_replace_file(full, bak)) {
                rx_hd_report(report, cap,
                             "HostDir writeback: %s overwritten, previous "
                             "host copy backed up to %s%s\n", host_rel,
                             rx_basename(bak),
                             (m && strcmp(host_sha, m->sha256))
                                 ? " (host had also changed: conflict)"
                                 : "");
            } else {
                rx_remove_file(tmp);
                rx_hd_report(report, cap,
                             "HostDir writeback: cannot back up %s; "
                             "guest version NOT written\n", full);
                ok = 0;
                continue;
            }
        } else {
            rx_hd_report(report, cap, "HostDir writeback: new file %s\n",
                         host_rel);
        }
        if (!rx_hd_replace_file(tmp, full)) {
            rx_remove_file(tmp);
            rx_hd_report(report, cap,
                         "HostDir writeback: cannot install %s\n", full);
            ok = 0;
            continue;
        }
        if (changed_out) (*changed_out)++;
        if (m) {
            rx_copy(m->sha256, sizeof m->sha256, guest_sha);
            m->size = g->size;
            uint64_t sz;
            int isd;
            rx_hd_stat(full, &sz, &isd, &m->mtime_sec, &m->mtime_ticks);
        } else {
            RxHdEntry ne;
            memset(&ne, 0, sizeof ne);
            rx_copy(ne.host_rel, sizeof ne.host_rel, host_rel);
            rx_copy(ne.guest_rel, sizeof ne.guest_rel, g->guest_rel);
            ne.size = g->size;
            rx_copy(ne.sha256, sizeof ne.sha256, guest_sha);
            uint64_t sz;
            int isd;
            rx_hd_stat(full, &sz, &isd, &ne.mtime_sec, &ne.mtime_ticks);
            rx_hd_list_push(manifest, &ne);
        }
    }
    /* Guest deletions: reported, never propagated to the host folder. */
    for (int j = 0; j < manifest->n; j++) {
        if (!rx_hd_find_guest(&img.entries, manifest->v[j].guest_rel)) {
            if (deleted_out) (*deleted_out)++;
            rx_hd_report(report, cap,
                         "HostDir writeback: guest deleted %s; host copy "
                         "kept (deletions are not propagated)\n",
                         manifest->v[j].host_rel);
        }
    }
    fclose(imgf);
    rx_hd_image_free(&img);
    return ok;
}

/* --- paths, mode, prepare --- */
static const char *rx_hostdir_mode_canonical(const char *v) {
    if (v && (rx_ieq(v, "readwrite") || rx_ieq(v, "rw") ||
              rx_ieq(v, "write")))
        return "readwrite";
    return "readonly";
}
/* Effective HostDir path: Info HostDir= wins; the global path applies
 * only when Info opts in via HostDirMode= (see header comment).
 * Returns 1 when HostDir is active for this game. */
static int rx_hostdir_resolve(const RxGame *g, const RxSettings *s,
                              char *path, size_t cap,
                              char *mode, size_t modecap) {
    const char *p = NULL;
    if (g->host_dir[0] && !rx_ieq(g->host_dir, "none") &&
        !rx_ieq(g->host_dir, "off"))
        p = g->host_dir;
    else if (g->host_dir_mode[0] && s->host_dir[0] &&
             !rx_ieq(s->host_dir, "none") && !rx_ieq(s->host_dir, "off"))
        p = s->host_dir;
    if (!p) return 0;
    rx_copy(path, cap, p);
    rx_copy(mode, modecap,
            rx_hostdir_mode_canonical(g->host_dir_mode[0]
                                          ? g->host_dir_mode
                                          : s->host_dir_mode));
    return 1;
}
static void rx_hostdir_paths(const char *root, const RxGame *g,
                             char *image, size_t icap,
                             char *manifest, size_t mcap) {
    char tmp[RX_PATH], dir[RX_PATH];
    rx_join(tmp, sizeof tmp, root, "saves");
    rx_join(dir, sizeof dir, tmp, g->code);
    if (image) rx_join(image, icap, dir, "hostdir.hdf");
    if (manifest) rx_join(manifest, mcap, dir, "hostdir-manifest.txt");
}
/* Machine actually passed to the engine: HostDir forces SUPER/XVI. */
static const char *rx_effective_machine(const RxGame *g,
                                        const RxSettings *s) {
    const char *m = g->machine[0] ? g->machine : s->machine;
    char path[RX_PATH], mode[16];
    if (rx_hostdir_resolve(g, s, path, sizeof path, mode, sizeof mode) &&
        !rx_ieq(m, "super") && !rx_ieq(m, "x68000super") &&
        !rx_ieq(m, "xvi") && !rx_ieq(m, "x68000xvi"))
        return "super";
    return m;
}
/* Scan the host folder and make saves\<CODE>\hostdir.hdf current,
 * rebuilding only on change. On success HDD2 points at the image. */
static int rx_hostdir_prepare(const char *root, RxGame *g,
                              const RxSettings *s,
                              char *report, size_t cap) {
    char host_dir[RX_PATH], mode[16];
    if (!rx_hostdir_resolve(g, s, host_dir, sizeof host_dir,
                            mode, sizeof mode))
        return 1;
    char image[RX_PATH], manifest_path[RX_PATH];
    rx_hostdir_paths(root, g, image, sizeof image,
                     manifest_path, sizeof manifest_path);
    if (!rx_dir_exists(host_dir)) {
        rx_hd_report(report, cap,
                     "HostDir folder does not exist: %s\n"
                     "Fix HostDir= in Info\\%s.ini (or RetroX68K.ini) "
                     "and try again.\n", host_dir, g->code);
        return 0;
    }
    {
        char tmp[RX_PATH], dir[RX_PATH];
        rx_join(tmp, sizeof tmp, root, "saves");
        rx_join(dir, sizeof dir, tmp, g->code);
        if (!rx_mkdir_p(dir)) {
            rx_hd_report(report, cap, "HostDir: cannot create %s\n", dir);
            return 0;
        }
    }
    RxHdManifest old;
    rx_hd_manifest_load(manifest_path, &old);
    char err[1024] = "";
    RxHdList cur;
    if (!rx_hd_scan(host_dir, old.loaded ? &old.entries : NULL, &cur,
                    err, sizeof err)) {
        rx_hd_report(report, cap, "%s", err);
        rx_hd_list_free(&old.entries);
        return 0;
    }
    uint64_t image_size = 0;
    int64_t image_ticks = 0;
    int image_exists = rx_hd_stat(image, &image_size, NULL, NULL,
                                  &image_ticks);
    int host_changed = !old.loaded ||
                       strcmp(old.host_dir, host_dir) != 0 ||
                       !rx_hd_entries_equal(&cur, &old.entries);
    int image_changed = !image_exists || !old.loaded ||
                        image_size != old.image_size ||
                        image_ticks != old.image_mtime_ticks;
    /* Readwrite: flush guest changes to the host before any rebuild
     * could discard them, then rescan so the rebuild includes them. */
    if (rx_ieq(mode, "readwrite") && image_exists && old.loaded &&
        (host_changed || image_changed)) {
        int changed = 0;
        if (!rx_hd_writeback(host_dir, image, &old.entries, report, cap,
                             &changed, NULL)) {
            rx_hd_list_free(&cur);
            rx_hd_list_free(&old.entries);
            return 0;
        }
        if (changed)
            rx_hd_report(report, cap,
                         "HostDir: wrote back %d guest change(s) before "
                         "rebuild.\n", changed);
        rx_hd_list_free(&cur);
        err[0] = 0;
        if (!rx_hd_scan(host_dir, &old.entries, &cur, err, sizeof err)) {
            rx_hd_report(report, cap, "%s", err);
            rx_hd_list_free(&old.entries);
            return 0;
        }
        host_changed = !rx_hd_entries_equal(&cur, &old.entries);
        image_changed = 1; /* manifest will be rewritten either way */
    }
    int rebuild = host_changed || image_changed || !image_exists;
    if (rebuild) {
        RxHdLayout lay;
        err[0] = 0;
        if (!rx_hd_layout(&cur, &lay, err, sizeof err)) {
            rx_hd_report(report, cap, "%s", err);
            rx_hd_list_free(&cur);
            rx_hd_list_free(&old.entries);
            return 0;
        }
        char tmp_image[RX_PATH];
        snprintf(tmp_image, sizeof tmp_image, "%s.tmp-%d", image,
#ifdef _WIN32
                 (int)GetCurrentProcessId()
#else
                 (int)getpid()
#endif
        );
        err[0] = 0;
        if (!rx_hd_build_image(host_dir, &cur, &lay, tmp_image,
                               err, sizeof err) ||
            !rx_hd_replace_file(tmp_image, image)) {
            rx_remove_file(tmp_image);
            rx_hd_report(report, cap, "%s",
                         err[0] ? err : "HostDir: cannot install image\n");
            rx_hd_list_free(&cur);
            rx_hd_list_free(&old.entries);
            return 0;
        }
        rx_hd_stat(image, &image_size, NULL, NULL, &image_ticks);
        int nfiles = 0;
        uint64_t bytes = 0;
        for (int i = 0; i < cur.n; i++)
            if (!cur.v[i].is_dir) { nfiles++; bytes += cur.v[i].size; }
        rx_hd_report(report, cap,
                     "HostDir %s (%s): built %s, %d files, %llu bytes, "
                     "image %llu bytes, cluster %u, root %d entries. "
                     "Machine forced to %s (SCSI), mounted as HDD2.\n",
                     host_dir, mode, image, nfiles,
                     (unsigned long long)bytes,
                     (unsigned long long)image_size,
                     lay.spc * RX_HD_SECTOR, lay.root_entries,
                     rx_effective_machine(g, s));
    } else {
        rx_hd_report(report, cap,
                     "HostDir %s (%s): folder unchanged, reusing %s "
                     "as HDD2 (Machine %s).\n",
                     host_dir, mode, image, rx_effective_machine(g, s));
    }
    if (!rx_hd_manifest_save(manifest_path, host_dir, mode, image_size,
                             image_ticks, &cur)) {
        rx_hd_report(report, cap,
                     "HostDir: cannot write manifest %s\n", manifest_path);
        rx_hd_list_free(&cur);
        rx_hd_list_free(&old.entries);
        return 0;
    }
    rx_hd_list_free(&cur);
    rx_hd_list_free(&old.entries);
    if (!g->hdd_present[1]) g->nhdd++;
    rx_copy(g->hdds[1], RX_PATH, image);
    g->hdd_present[1] = 1;
    return 1;
}
/* After the engine exits (readwrite only): write guest changes back
 * and refresh the manifest so the next launch does not rebuild. */
static int rx_hostdir_writeback_after(const char *root, RxGame *g,
                                      const RxSettings *s,
                                      char *report, size_t cap,
                                      int *changed_out) {
    if (changed_out) *changed_out = 0;
    char host_dir[RX_PATH], mode[16];
    if (!rx_hostdir_resolve(g, s, host_dir, sizeof host_dir,
                            mode, sizeof mode) ||
        !rx_ieq(mode, "readwrite"))
        return 1;
    char image[RX_PATH], manifest_path[RX_PATH];
    rx_hostdir_paths(root, g, image, sizeof image,
                     manifest_path, sizeof manifest_path);
    RxHdManifest m;
    if (!rx_hd_manifest_load(manifest_path, &m)) {
        rx_hd_report(report, cap,
                     "HostDir writeback: manifest missing, skipped.\n");
        return 0;
    }
    int changed = 0, deleted = 0;
    int ok = rx_hd_writeback(host_dir, image, &m.entries, report, cap,
                             &changed, &deleted);
    uint64_t image_size = 0;
    int64_t image_ticks = 0;
    rx_hd_stat(image, &image_size, NULL, NULL, &image_ticks);
    /* Manifest entries now describe the host folder after writeback.
     * Guest deletions keep their host copies; invalidate the recorded
     * image stamp so the next prepare rebuilds and the file reappears
     * in the guest instead of the deletion silently persisting. */
    if (deleted) image_ticks = 0;
    qsort(m.entries.v, (size_t)m.entries.n, sizeof(RxHdEntry),
          rx_hd_cmp_entry);
    if (!rx_hd_manifest_save(manifest_path, host_dir, mode, image_size,
                             image_ticks, &m.entries))
        ok = 0;
    rx_hd_list_free(&m.entries);
    if (changed_out) *changed_out = changed;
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
static const char *rx_engine_machine_name(const char *m) {
    if (rx_ieq(m, "x68000super") || rx_ieq(m, "super")) return "X68000SUPER";
    if (rx_ieq(m, "x68000xvi") || rx_ieq(m, "xvi")) return "X68000XVI";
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
static int rx_virtual_keyboard_on(const RxGame *g, const RxSettings *s) {
    return g->virtual_keyboard >= 0 ? g->virtual_keyboard
                                    : s->virtual_keyboard;
}
/* Boot warp: Info BootWarp= wins, then the F2 global, and Dracula
   defaults on (its black loading screen is 1-2 minutes; Chang
   2026-12-15 asked to speed the front up). Info BootWarp=off or
   F2 off with BootWarp=off in Info disables it per game. */
static const char *rx_effective_load_accel(const RxGame *g,
                                           const RxSettings *s) {
    if (g->load_accel[0]) return rx_load_accel_canonical(g->load_accel);
    if (g->boot_warp >= 0) return g->boot_warp ? "boot" : "off";
    if (!rx_ieq(s->load_accel, "off"))
        return rx_load_accel_canonical(s->load_accel);
    if (s->boot_warp) return "boot";
    /* Dracula's black loading screen is 1-2 minutes: boot warp by
       default; Info LoadAccel=off disables it per game. */
    if (rx_ieq(rx_canonical_code(g->code), "DRACULA_X68K")) return "boot";
    return "off";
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
        const char *m = rx_effective_machine(g, s); /* HostDir forces SUPER/XVI */
        size_t n = strlen(out);
        snprintf(out + n, cap - n, " --machine %s",
                 rx_engine_machine_name(m));
    }
    /* Virtual Japanese keyboard: F2/Info setting, default off. When on,
       cheats are disabled in the engine and Right Ctrl+K toggles the
       special-key bezel (XF1-XF5 first). */
    {
        size_t n = strlen(out);
        snprintf(out + n, cap - n, " --virtual-keyboard %s",
                 rx_virtual_keyboard_on(g, s) ? "on" : "off");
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
       together): off/auto/boot/manual; warp mutes audio+MIDI so
       notes never burst, picture resumes normal speed. */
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
    /* FDD1 swap list: Disk 1 first, then Disk 3+ as swap candidates. */
    if (g->ndisk > 0) {
        rx_append_option_path(out, cap, "--fdd1", g->disks[0]);
        for (int i = 2; i < g->ndisk; i++)
            rx_append_option_path(out, cap, "--fdd1", g->disks[i]);
    }
    /* FDD2 swap list: Disk 2 first, then the same Disk 3+ candidates.
       Thus two-disk games start fully mounted, while later disks can be
       swapped into either drive with Right Ctrl+1 / Right Ctrl+2. */
    if (g->ndisk > 1) {
        rx_append_option_path(out, cap, "--fdd2", g->disks[1]);
        for (int i = 2; i < g->ndisk; i++)
            rx_append_option_path(out, cap, "--fdd2", g->disks[i]);
    }
    if (g->hdd_present[0])
        rx_append_option_path(out, cap, "--hdd1", g->hdds[0]);
    if (g->hdd_present[1])
        rx_append_option_path(out, cap, "--hdd2", g->hdds[1]);
    /* SCSI CD-ROM exists only on SUPER/XVI. Reserve the launcher path
       (--cdrom repeatable, Right Ctrl+3 swaps) but do not pass CD images
       to the original SASI model. CDDA/ISO/CUE are untested here. */
    {
        const char *m = rx_effective_machine(g, s); /* HostDir forces SUPER/XVI */
        const char *engine_machine = rx_engine_machine_name(m);
        if (strcmp(engine_machine, "X68000") != 0) {
            for (int i = 0; i < g->ncd; i++)
                rx_append_option_path(out, cap, "--cdrom", g->cds[i]);
        }
    }
}


/* ---------- BIOS (ROM set) gate ----------
   The engine matches ROMs by BLAKE3 content hash and file names do not
   matter to it (doc/roms.md). The launcher cannot hash-check cheaply, so
   it gates on presence-by-size: a slot counts as present when some file
   in engines\roms\x68k\ has exactly the required size (canonical names
   below are the usual ones). That catches the known incomplete sets
   (e.g. only cgrom.dat + SUPER iplrom.dat, which boots NO model) before
   launch instead of fake-launching into an engine error; the engine
   still does the real BLAKE3 verification. */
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
static const RxRomSlot rx_roms_super[] = {
    {"iplrom.dat", "SUPER IPL V1.0", 128u * 1024u,
     "10ecab1df03426f4823de6cca28a26818b471b9ca20943441ba73c8fd0cd710f"},
    {"scsiinsu.bin", "SUPER 內建 SCSI ROM", 8u * 1024u,
     "7ac5c8fa53d2693ee61ada293efd1f681b1390ef50c1117ddcf52d2280468c20"},
};
static const RxRomSlot rx_roms_xvi[] = {
    {"iplromxv.dat", "XVI IPL V1.1", 128u * 1024u,
     "06d3d6365d2b4079abf37d362a393f9224e472b8321e1826fef0a263d9e26590"},
    {"scsiinco.bin", "XVI 相容內建 SCSI ROM", 8u * 1024u,
     "08e08002db7e47bdf6f2f60066f7253eb94791fb2aa17b392e26d23d72e0c19f"},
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
    const char *engine_machine = rx_engine_machine_name(machine);
    const RxRomSlot *slots = rx_roms_x68000;
    int nslots = 2;
    if (!strcmp(engine_machine, "X68000SUPER")) { slots = rx_roms_super; nslots = 2; }
    if (!strcmp(engine_machine, "X68000XVI")) { slots = rx_roms_xvi; nslots = 2; }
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
        /* Canonical name + exact size first. Size-only fallback accepts
           MAME-named dumps, but a file carrying another slot's canonical
           name (e.g. SUPER iplrom.dat) never fills this slot (XVI IPL):
           same size, wrong content, engine BLAKE3 would reject it. */
        static const char *known[] = {
            "cgrom.dat", "rh-ix0897cezz.ic12", "rh-ix0898cezz.ic11",
            "iplrom.dat", "scsiinsu.bin", "iplromxv.dat", "scsiinco.bin", NULL};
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
                 "機型 %s 需要完整 ROM 組，缺檔不啟動（不假啟動）。\n"
                 "注意：只有 cgrom.dat + SUPER 的 iplrom.dat 時三機型都開不了"
                 "（原版缺 IPL even/odd、SUPER 缺 scsiinsu.bin、XVI 缺 "
                 "iplromxv.dat + scsiinco.bin）。",
                 engine_machine);
    } else {
        snprintf(out, cap, "BIOS 齊（%s：CGROM + IPL%s，大小比對通過；"
                 "引擎啟動時再以 BLAKE3 驗內容）",
                 engine_machine,
                 strcmp(engine_machine, "X68000") ? " + SCSI ROM" : " even/odd");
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
    g.virtual_keyboard = -1;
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
    int expect_fdd1 = ndisk ? 1 + (ndisk > 2 ? ndisk - 2 : 0) : 0;
    int expect_fdd2 = ndisk > 1 ? 1 + (ndisk > 2 ? ndisk - 2 : 0) : 0;
    int ok = rx_count_substr(cmd, "--fdd1 ") == expect_fdd1 &&
             rx_count_substr(cmd, "--fdd2 ") == expect_fdd2 &&
             rx_count_substr(cmd, "--hdd1 ") == (with_hdd ? 1 : 0) &&
             !strstr(cmd, ".hdi");
    if (ndisk >= 2)
        ok = ok && strstr(cmd, "--fdd1 \"GAME\\SELFTEST\\Disk1.dim\"") &&
             strstr(cmd, "--fdd2 \"GAME\\SELFTEST\\Disk2.dim\"");
    if (ndisk >= 3)
        ok = ok && strstr(cmd, "--fdd1 \"GAME\\SELFTEST\\Disk3.dim\"") &&
             strstr(cmd, "--fdd2 \"GAME\\SELFTEST\\Disk3.dim\"");
    if (ndisk >= 5)
        ok = ok && rx_count_substr(cmd, "Disk5.dim") == 2;
    printf("%s %s\n  %s\n", ok ? "PASS" : "FAIL", label, cmd);
    return ok;
}

/* HostDir builder self-test: build a small folder into a SCSI image,
 * parse it back and compare every file, then exercise readonly
 * protection, rebuild-on-change, readwrite writeback with backups,
 * guest-new files and guest deletions. Fixture lives in /tmp. */
static int rx_hd_test_write(const char *path, const void *data, size_t n) {
    FILE *f = rx_fopen(path, "wb");
    if (!f) return 0;
    int ok = fwrite(data, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}
static int rx_hd_test_flip_guest_byte(const char *image,
                                      const char *guest_rel) {
    char err[256] = "";
    RxHdImage img;
    if (!rx_hd_parse_image(image, &img, err, sizeof err)) return 0;
    const RxHdEntry *e = rx_hd_find_guest(&img.entries, guest_rel);
    int ok = 0;
    if (e && e->first_cluster >= 2) {
        uint64_t off = (uint64_t)img.lay.data_off +
                       (uint64_t)(e->first_cluster - 2) *
                           img.lay.spc * RX_HD_SECTOR;
        FILE *f = rx_fopen(image, "r+b");
        if (f) {
            unsigned char b = 0;
            ok = rx_hd_read_at(f, off, &b, 1);
            b ^= 0xFF;
            ok = ok && rx_hd_write_at(f, off, &b, 1);
            ok = fclose(f) == 0 && ok;
        }
    }
    rx_hd_image_free(&img);
    return ok;
}
static int rx_hd_test_add_guest_file(const char *image,
                                     const char *display,
                                     const char *content) {
    char err[256] = "";
    RxHdImage img;
    if (!rx_hd_parse_image(image, &img, err, sizeof err)) return 0;
    uint32_t cluster = 0;
    for (uint32_t i = 2; i < img.lay.clusters + 2; i++)
        if (!img.fat[i]) { cluster = i; break; }
    int ok = cluster != 0;
    FILE *f = ok ? rx_fopen(image, "r+b") : NULL;
    ok = ok && f != NULL;
    if (ok) {
        uint32_t cluster_bytes = (uint32_t)img.lay.spc * RX_HD_SECTOR;
        uint64_t off = (uint64_t)img.lay.data_off +
                       (uint64_t)(cluster - 2) * cluster_bytes;
        ok = rx_hd_write_at(f, off, content, strlen(content));
        /* FAT chain end in both FAT copies (big-endian). */
        unsigned char fe[2];
        rx_hd_put_be16(fe, 0xFFFF);
        ok = ok && rx_hd_write_at(f, img.lay.fat_off + cluster * 2, fe, 2) &&
             rx_hd_write_at(f, img.lay.fat_off +
                                   (uint32_t)img.lay.nfsect * RX_HD_SECTOR +
                                   cluster * 2, fe, 2);
        /* Free root slot. */
        int placed = 0;
        for (int i = 0; ok && i < img.lay.root_entries && !placed; i++) {
            unsigned char ent[32];
            ok = rx_hd_read_at(f, img.lay.root_off + (uint32_t)i * 32,
                               ent, 32);
            if (ok && (ent[0] == 0x00 || ent[0] == 0xE5)) {
                rx_hd_dir_entry(ent, display, 0, cluster,
                                strlen(content), 1700000000);
                ok = rx_hd_write_at(f, img.lay.root_off + (uint32_t)i * 32,
                                    ent, 32);
                placed = 1;
            }
        }
        ok = ok && placed;
    }
    if (f) ok = fclose(f) == 0 && ok;
    rx_hd_image_free(&img);
    return ok;
}
static int rx_hd_test_delete_guest(const char *image, const char *display) {
    char err[256] = "";
    RxHdImage img;
    if (!rx_hd_parse_image(image, &img, err, sizeof err)) return 0;
    FILE *f = rx_fopen(image, "r+b");
    int ok = f != NULL, done = 0;
    for (int i = 0; ok && i < img.lay.root_entries && !done; i++) {
        unsigned char ent[32];
        ok = rx_hd_read_at(f, img.lay.root_off + (uint32_t)i * 32, ent, 32);
        if (!ok || ent[0] == 0x00) break;
        char name[40];
        rx_hd_display_name(ent, name, sizeof name);
        if (!strcmp(name, display)) {
            unsigned char del = 0xE5;
            ok = rx_hd_write_at(f, img.lay.root_off + (uint32_t)i * 32,
                                &del, 1);
            done = 1;
        }
    }
    if (f) ok = fclose(f) == 0 && ok;
    rx_hd_image_free(&img);
    return ok && done;
}
static int rx_hostdir_selftest(void) {
    int ok = 1;
    /* SHA-256 known vector. */
    {
        RxSha256 sha;
        char hex[65];
        rx_sha_init(&sha);
        rx_sha_update(&sha, "abc", 3);
        rx_sha_final_hex(&sha, hex);
        ok = ok && !strcmp(hex,
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    }
    /* 8.3 mangling + Shift-JIS kana. */
    {
        char out[32], sjis[RX_PATH];
        rx_hd_mangle83("LONGFILENAME.MDX", 1, out, sizeof out);
        ok = ok && !strcmp(out, "LONGFI~1.MDX");
        rx_hd_utf8_to_sjis("あいうえお.MDX", sjis, sizeof sjis);
        /* 5 kana = 10 SJIS bytes; truncated to 4 kana in 8.3. */
        rx_hd_mangle83(sjis, 1, out, sizeof out);
        ok = ok && strlen(out) == 12 && !memcmp(out + 8, ".MDX", 4);
        printf("%s self-test hostdir sha256/8.3/sjis (%s)\n",
               ok ? "PASS" : "FAIL", out);
    }
    char base[] = "/tmp/retrox68k-hostdir-XXXXXX";
    if (!mkdtemp(base)) {
        printf("FAIL self-test hostdir mkdtemp\n");
        return 0;
    }
    char host[RX_PATH], root[RX_PATH], path[RX_PATH];
    snprintf(host, sizeof host, "%s/host", base);
    snprintf(root, sizeof root, "%s/root", base);
    rx_mkdir_p(host);
    rx_mkdir_p(root);
    /* Fixture: root files, long-name collisions, Japanese subfolder,
     * nested folder, empty file, multi-cluster file. */
    static unsigned char pattern[300000];
    for (size_t i = 0; i < sizeof pattern; i++)
        pattern[i] = (unsigned char)(i * 31 + 7);
    snprintf(path, sizeof path, "%s/BD.MDX", host);
    ok = ok && rx_hd_test_write(path, pattern, 22514);
    snprintf(path, sizeof path, "%s/LONGFILENAME1.MDX", host);
    ok = ok && rx_hd_test_write(path, "one", 3);
    snprintf(path, sizeof path, "%s/LONGFILENAME2.MDX", host);
    ok = ok && rx_hd_test_write(path, "two!", 4);
    snprintf(path, sizeof path, "%s/EMPTY.MDX", host);
    ok = ok && rx_hd_test_write(path, "", 0);
    snprintf(path, sizeof path, "%s/BIG.PDX", host);
    ok = ok && rx_hd_test_write(path, pattern, sizeof pattern);
    snprintf(path, sizeof path, "%s/音楽", host);
    rx_mkdir_p(path);
    snprintf(path, sizeof path, "%s/音楽/あいうえおかきくけこ.MDX", host);
    ok = ok && rx_hd_test_write(path, pattern, 5000);
    snprintf(path, sizeof path, "%s/音楽/nested", host);
    rx_mkdir_p(path);
    snprintf(path, sizeof path, "%s/音楽/nested/SONG.MDX", host);
    ok = ok && rx_hd_test_write(path, "song", 4);

    static RxGame g;
    static RxSettings s;
    memset(&g, 0, sizeof g);
    g.virtual_keyboard = -1;
    g.boot_warp = -1;
    g.mouse_capture = -1;
    g.crt_scan = g.crt_curve = g.crt_mask = g.crt_glow =
        g.crt_vignette = -1;
    rx_copy(g.code, sizeof g.code, "HOSTTEST");
    rx_copy(g.dir, sizeof g.dir, "GAME\\HOSTTEST");
    rx_copy(g.host_dir, sizeof g.host_dir, host);
    rx_copy(g.host_dir_mode, sizeof g.host_dir_mode, "readonly");
    rx_settings_default(&s); /* machine x68000: HostDir must force super */
    static char report[8192];
    report[0] = 0;
    ok = ok && rx_hostdir_prepare(root, &g, &s, report, sizeof report);
    printf("hostdir prepare: %s", report);
    ok = ok && g.hdd_present[1] &&
         !strcmp(rx_effective_machine(&g, &s), "super");
    {
        static char cmd[RX_COMMAND];
        rx_build_command(root, &g, &s, cmd, sizeof cmd);
        ok = ok && strstr(cmd, "--machine X68000SUPER") &&
             strstr(cmd, "--hdd2 ") && strstr(cmd, "hostdir.hdf");
        printf("%s self-test hostdir forces SUPER + HDD2\n  %s\n",
               ok ? "PASS" : "FAIL", cmd);
    }
    char image[RX_PATH], manifest_path[RX_PATH];
    rx_hostdir_paths(root, &g, image, sizeof image,
                     manifest_path, sizeof manifest_path);
    /* Parse back: every manifest file's guest bytes hash to the host. */
    {
        RxHdManifest m;
        char err[256] = "";
        RxHdImage img;
        int vok = rx_hd_manifest_load(manifest_path, &m) &&
                  rx_hd_parse_image(image, &img, err, sizeof err);
        FILE *imgf = vok ? rx_fopen(image, "rb") : NULL;
        vok = vok && imgf != NULL;
        int files = 0;
        for (int i = 0; vok && i < m.entries.n; i++) {
            if (m.entries.v[i].is_dir) continue;
            files++;
            const RxHdEntry *ge =
                rx_hd_find_guest(&img.entries, m.entries.v[i].guest_rel);
            char sha[65] = "";
            vok = ge && rx_hd_extract(imgf, &img, ge, NULL, sha) >= 0 &&
                  !strcmp(sha, m.entries.v[i].sha256) &&
                  ge->size == m.entries.v[i].size;
            if (!vok)
                printf("hostdir verify mismatch: %s -> %s\n",
                       m.entries.v[i].host_rel, m.entries.v[i].guest_rel);
        }
        printf("%s self-test hostdir build+parse-back %d files "
               "(image %llu bytes, %d guest entries)\n",
               vok ? "PASS" : "FAIL", files,
               (unsigned long long)m.image_size, img.entries.n);
        ok = ok && vok && files == 7;
        if (imgf) fclose(imgf);
        rx_hd_image_free(&img);
        rx_hd_list_free(&m.entries);
    }
    /* Unchanged folder: reuse, no rebuild. */
    {
        uint64_t sz;
        int64_t ticks1, ticks2;
        rx_hd_stat(image, &sz, NULL, NULL, &ticks1);
        report[0] = 0;
        ok = ok && rx_hostdir_prepare(root, &g, &s, report, sizeof report) &&
             strstr(report, "unchanged, reusing") != NULL;
        rx_hd_stat(image, &sz, NULL, NULL, &ticks2);
        ok = ok && ticks1 == ticks2;
        printf("%s self-test hostdir unchanged reuse\n", ok ? "PASS" : "FAIL");
    }
    /* Host change: rebuild. */
    {
        snprintf(path, sizeof path, "%s/BD.MDX", host);
        FILE *f = rx_fopen(path, "ab");
        ok = ok && f && fputc(0x42, f) == 0x42 && fclose(f) == 0;
        report[0] = 0;
        ok = ok && rx_hostdir_prepare(root, &g, &s, report, sizeof report) &&
             strstr(report, "built") != NULL;
        printf("%s self-test hostdir rebuild on host change\n",
               ok ? "PASS" : "FAIL");
    }
    /* Readonly: guest writes to the cache never reach the host folder
     * and are discarded by the next prepare. */
    {
        char host_sha_before[65], host_sha_after[65];
        snprintf(path, sizeof path, "%s/BD.MDX", host);
        rx_sha256_file(path, host_sha_before);
        ok = ok && rx_hd_test_flip_guest_byte(image, "BD.MDX");
        report[0] = 0;
        ok = ok && rx_hostdir_prepare(root, &g, &s, report, sizeof report);
        rx_sha256_file(path, host_sha_after);
        ok = ok && !strcmp(host_sha_before, host_sha_after);
        printf("%s self-test hostdir readonly protects host folder\n",
               ok ? "PASS" : "FAIL");
    }
    /* Readwrite: guest change + guest-new file write back with backup;
     * guest deletion is reported, host copy kept, file reappears. */
    {
        rx_copy(g.host_dir_mode, sizeof g.host_dir_mode, "readwrite");
        report[0] = 0;
        ok = ok && rx_hostdir_prepare(root, &g, &s, report, sizeof report);
        char host_sha_before[65];
        snprintf(path, sizeof path, "%s/BD.MDX", host);
        rx_sha256_file(path, host_sha_before);
        ok = ok && rx_hd_test_flip_guest_byte(image, "BD.MDX");
        ok = ok && rx_hd_test_add_guest_file(image, "NEWSONG.MDX",
                                             "guest-made");
        report[0] = 0;
        int changed = 0;
        ok = ok && rx_hostdir_writeback_after(root, &g, &s, report,
                                              sizeof report, &changed);
        printf("hostdir writeback: %s", report);
        char host_sha_after[65];
        rx_sha256_file(path, host_sha_after);
        ok = ok && changed >= 2 &&
             strcmp(host_sha_before, host_sha_after) != 0 &&
             strstr(report, "backed up") != NULL;
        snprintf(path, sizeof path, "%s/NEWSONG.MDX", host);
        char new_sha[65] = "", expect_sha[65];
        RxSha256 sha;
        rx_sha_init(&sha);
        rx_sha_update(&sha, "guest-made", 10);
        rx_sha_final_hex(&sha, expect_sha);
        ok = ok && rx_sha256_file(path, new_sha) &&
             !strcmp(new_sha, expect_sha);
        printf("%s self-test hostdir readwrite writeback + backup + new\n",
               ok ? "PASS" : "FAIL");
        /* Deletion: host copy kept, next prepare rebuilds it back. */
        ok = ok && rx_hd_test_delete_guest(image, "NEWSONG.MDX");
        report[0] = 0;
        changed = 0;
        ok = ok && rx_hostdir_writeback_after(root, &g, &s, report,
                                              sizeof report, &changed) &&
             strstr(report, "deletions are not propagated") != NULL &&
             rx_file_exists(path);
        report[0] = 0;
        ok = ok && rx_hostdir_prepare(root, &g, &s, report, sizeof report);
        char err[256] = "";
        RxHdImage img;
        ok = ok && rx_hd_parse_image(image, &img, err, sizeof err) &&
             rx_hd_find_guest(&img.entries, "NEWSONG.MDX") != NULL;
        rx_hd_image_free(&img);
        printf("%s self-test hostdir guest deletion kept + restored\n",
               ok ? "PASS" : "FAIL");
    }
    printf("hostdir fixture kept at %s (image %s)\n", base, image);
    return ok;
}

int main(int argc, char **argv) {
    const char *root = argc > 1 ? argv[1] : ".";
    RxSettings s;
    rx_settings_load(root, &s);
    printf("settings: MidiMode=%s MidiDevice=%s MidiInDevice=%s Machine=%s Bezel=%d VirtualKeyboard=%s "
           "LoadAccel=%s Language=%s Filter=%s CrtScan=%d CrtCurve=%d CrtMask=%s CrtGlow=%s CrtVignette=%s MountWindow=%s HostDir=%s HostDirMode=%s\n",
           s.midi_mode, s.midi_device, s.midi_in_device, s.machine, s.bezel,
           s.virtual_keyboard ? "on" : "off", s.load_accel, s.language, rx_filter_canonical(s.filter),
           s.crt_scan, s.crt_curve,
           s.crt_mask ? "on" : "off", s.crt_glow ? "on" : "off",
           s.crt_vignette ? "on" : "off", s.mount_window ? "on" : "off",
           s.host_dir[0] ? s.host_dir : "(unset)", s.host_dir_mode);
    static RxGame games[RX_MAX_GAMES];
    int n = rx_scan_games(root, &s, games, RX_MAX_GAMES);
    printf("games: %d\n", n);
    for (int i = 0; i < n; i++) {
        static char cmd[RX_COMMAND];
        rx_build_command(root, &games[i], &s, cmd, sizeof cmd);
        printf("[%s] %s floppies=%d hdds=%d cds=%d unsupported=%d cover=%d\n  %s\n",
               games[i].code, games[i].title, games[i].ndisk,
               games[i].nhdd, games[i].ncd, games[i].nunsupported, games[i].has_cover, cmd);
        for (int j = 0; j < games[i].nunsupported; j++)
            printf("  unsupported HDD image (not passed): %s\n",
                   games[i].unsupported[j]);
    }
    int ok = rx_is_floppy_ext("a.DIM") && rx_is_floppy_ext("b.xdf") &&
             rx_is_hdd_ext("c.HDF") && !rx_is_floppy_ext("c.hdf") &&
             rx_is_unsupported_hdd_ext("d.hdi") &&
             rx_is_unsupported_hdd_ext("e.hds") && rx_is_cd_ext("f.cue") && rx_is_cd_ext("g.iso") &&
             !rx_is_media_ext("f.txt") && rx_ieq("SC-8850", "sc-8850");
    printf("%s self-test extension classification\n", ok ? "PASS" : "FAIL");
    ok = rx_selftest_command(&s, 2, 0, "2 floppies: FDD1+FDD2, no swap") && ok;
    ok = rx_selftest_command(&s, 3, 0, "3 floppies: Disk3 in both swap lists") && ok;
    ok = rx_selftest_command(&s, 5, 0, "5 floppies: Disk3-5 in both swap lists") && ok;
    ok = rx_selftest_command(&s, 0, 1, "HDD only: --hdd1, no floppy") && ok;
    ok = rx_selftest_command(&s, 2, 1, "2 floppies + MiSTer SASI .hdf") && ok;
    {
        const char *machines[] = {"x68000", "super", "xvi"};
        for (int i = 0; i < 3; i++) {
            static char report[4096];
            int missing = rx_bios_report(root, machines[i], report, sizeof report);
            printf("bios[%s] missing=%d\n%s\n", machines[i], missing, report);
        }
        /* Per-game MidiMode/Joypad command checks. */
        static RxGame g;
        static char cmd[RX_COMMAND];
        memset(&g, 0, sizeof g);
        g.virtual_keyboard = -1;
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
        /* Load acceleration (unified): Dracula built-in boot, other
           games off, F2 auto/manual, Info LoadAccel=off wins over
           the built-in, legacy BootWarp=on still maps to boot. */
        g.boot_warp = -1; s.boot_warp = 0; g.load_accel[0] = 0;
        rx_copy(s.load_accel, sizeof s.load_accel, "off");
        rx_copy(g.code, sizeof g.code, "DRACULA_X68K");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = strstr(cmd, "--load-accel boot") != NULL;
        rx_copy(g.code, sizeof g.code, "GAROU_X68K");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = ok2 && strstr(cmd, "--load-accel off") != NULL;
        rx_copy(s.load_accel, sizeof s.load_accel, "auto");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = ok2 && strstr(cmd, "--load-accel auto") != NULL;
        rx_copy(s.load_accel, sizeof s.load_accel, "manual");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = ok2 && strstr(cmd, "--load-accel manual") != NULL;
        rx_copy(s.load_accel, sizeof s.load_accel, "off");
        rx_copy(g.code, sizeof g.code, "DRACULA_X68K");
        rx_copy(g.load_accel, sizeof g.load_accel, "off");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = ok2 && strstr(cmd, "--load-accel off") != NULL;
        g.load_accel[0] = 0; g.boot_warp = 1;
        rx_copy(g.code, sizeof g.code, "GAROU_X68K");
        rx_build_command(".", &g, &s, cmd, sizeof cmd);
        ok2 = ok2 && strstr(cmd, "--load-accel boot") != NULL;
        g.boot_warp = -1;
        ok2 = ok2 && !strcmp(rx_language_canonical("ja"), "ja") &&
              !strcmp(rx_language_canonical("en"), "en") &&
              !strcmp(rx_language_canonical("xx"), "zh-TW");
        printf("%s self-test load-accel off/auto/boot/manual + language\n  %s\n",
               ok2 ? "PASS" : "FAIL", cmd);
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
        ok2 = ok2 && rx_parse_ipc_status(line, boot, sizeof boot, paths) &&
              !strcmp(boot, "hdd1") && !strcmp(paths[0], "-") &&
              !strcmp(paths[1], "GAME\\X\\Disk 2.dim") &&
              !strcmp(paths[2], "GAME\\X\\game.hdf");
        char bad[] = "err auth";
        ok2 = ok2 && !rx_parse_ipc_status(bad, boot, sizeof boot, paths);
        printf("%s self-test mount letters + ipc status parse\n",
               ok2 ? "PASS" : "FAIL");
        ok = ok2 && ok;
    }
    {
        /* Menu UX P0+P1 + F3: language cycle, ini round-trip of
           Language/LastGame/LastScroll, honest status badge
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
        printf("%s self-test UX F3 cycle + ini remember + badge states\n",
               ok2 ? "PASS" : "FAIL");
        ok = ok2 && ok;
    }
    ok = rx_hostdir_selftest() && ok;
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
static HWND g_btns[5];
static wchar_t g_notice[256]; /* one-line notice (e.g. F3 font note),
                                 shown in the footer until selection moves */
static void rx_refresh_detail(void);
static int g_direct_index = -1; /* no-UI direct launch: GAME subdir name arg */
static int g_mount_override = -1; /* --mount-window=1 / --no-mount-window=0 */
/* Mount window on? Flag wins; no-UI direct launch defaults on;
   UI launch follows the F2 MountWindow checkbox. */
static int rx_mount_window_on(void) {
    if (g_mount_override >= 0) return g_mount_override;
    if (g_direct_index >= 0) return 1;
    return g_set.mount_window;
}
static int rx_mount_child_main(const char *port_file, DWORD engine_pid,
                               const char *title, const char *game_dir,
                               const char *machine);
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
             g_font_cover_title, g_font_f1, g_font_f2;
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

/* UI language: zh-TW (default) / en / ja, F2 dropdown, ini Language=.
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
        return rx_tr(L"缺媒體", L"No media", L"メディアなし");
    return rx_tr(L"未就緒", L"Not ready", L"未準備");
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
static const wchar_t *rx_next_lang_label(void) {
    const char *n = rx_language_next(g_set.language);
    if (rx_ieq(n, "en")) return L"English";
    if (rx_ieq(n, "ja")) return L"日本語";
    return L"繁體中文";
}
static void rx_refresh_buttons(void) {
    const wchar_t *btns[5];
    btns[0] = rx_tr(L"啟動", L"Start", L"開始");
    btns[1] = rx_tr(L"F1 說明", L"F1 Help", L"F1 ヘルプ");
    btns[2] = rx_tr(L"F2 設定", L"F2 Settings", L"F2 設定");
    btns[3] = rx_tr(L"F5 掃描", L"F5 Rescan", L"F5 再スキャン");
    btns[4] = rx_tr(L"指令預覽", L"Command", L"コマンド");
    for (int i = 0; i < 5; i++)
        if (g_btns[i]) SetWindowTextW(g_btns[i], btns[i]);
}
static HFONT rx_make_font(int px, int bold) {
    const wchar_t *face = rx_ieq(g_set.language, "ja")
                              ? L"Yu Gothic UI"
                              : rx_ieq(g_set.language, "en")
                                    ? L"Segoe UI"
                                    : L"Microsoft JhengHei UI";
    return CreateFontW(-px, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, 0, 0, 0,
                       DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
}
static void rx_theme_init(void) {
    g_br_bg = CreateSolidBrush(RX_BG);
    g_br_header = CreateSolidBrush(RX_HEADER);
    g_br_panel = CreateSolidBrush(RX_PANEL);
    g_br_inset = CreateSolidBrush(RX_INSET);
    g_br_sel = CreateSolidBrush(RX_SEL);
    g_font_title = rx_make_font(32, 1);        /* header brand */
    g_font_head = rx_make_font(20, 0);         /* header right */
    g_font_list = rx_make_font(24, 0);         /* game titles */
    g_font_num = rx_make_font(20, 1);          /* [n] */
    g_font_sub = rx_make_font(15, 0);          /* row sub-line */
    g_font_badge = rx_make_font(15, 1);        /* status badge */
    g_font_detail = rx_make_font(17, 0);
    g_font_ui = rx_make_font(18, 0);           /* status/footer */
    g_font_btn = rx_make_font(17, 0);
    g_font_cover_title = rx_make_font(30, 1);  /* right title */
    g_font_f1 = rx_make_font(19, 0);
    g_font_f2 = rx_make_font(19, 0);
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
static void rx_draw_button(DRAWITEMSTRUCT *d) {
    wchar_t text[128];
    GetWindowTextW(d->hwndItem, text, 128);
    int pressed = (d->itemState & ODS_SELECTED) != 0;
    int focused = (d->itemState & ODS_FOCUS) != 0;
    rx_fill(d->hDC, &d->rcItem, pressed ? g_br_sel : g_br_panel);
    rx_frame(d->hDC, &d->rcItem, focused ? RX_GOLD : RX_BORDER);
    int disabled = (d->itemState & ODS_DISABLED) != 0;
    rx_draw_text(d->hDC, text, d->rcItem,
                 disabled ? RX_MUTED : focused ? RX_GOLD : RX_TEXT,
                 g_font_btn, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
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
   so it honestly applies at next launch: the footer notice and F1
   both say so instead of pretending it switched. F2 keeps its
   language row. Menu layer only: in-game F11 stays guest XF1. */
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
    int content_top = 84, content_bottom = h - 64;
    if (content_bottom < content_top + 200) content_bottom = content_top + 200;
    int list_w = w * 38 / 100;
    if (list_w < 360) list_w = 360;
    if (list_w > 520) list_w = 520;
    SetRect(&g_rc_list, 24, content_top, 24 + list_w, content_bottom);
    SetRect(&g_rc_right, g_rc_list.right + 24, content_top, w - 24,
            content_bottom);
    /* Cover about a third of the right pane height (P1): the detail
       three lines + intro get the rest of the room. */
    int cover_h = (content_bottom - content_top) / 3;
    if (cover_h > 260) cover_h = 260;
    if (cover_h < 120) cover_h = 120;
    SetRect(&g_rc_cover, g_rc_right.left, content_top, g_rc_right.right,
            content_top + cover_h);
    SetRect(&g_rc_gametitle, g_rc_right.left, g_rc_cover.bottom + 10,
            g_rc_right.right, g_rc_cover.bottom + 52);
    if (g_list)
        MoveWindow(g_list, g_rc_list.left, g_rc_list.top,
                   g_rc_list.right - g_rc_list.left,
                   g_rc_list.bottom - g_rc_list.top, TRUE);
    if (g_cover)
        MoveWindow(g_cover, g_rc_cover.left, g_rc_cover.top,
                   g_rc_cover.right - g_rc_cover.left,
                   g_rc_cover.bottom - g_rc_cover.top, TRUE);
    if (g_detail)
        MoveWindow(g_detail, g_rc_right.left, g_rc_gametitle.bottom + 6,
                   g_rc_right.right - g_rc_right.left,
                   content_bottom - g_rc_gametitle.bottom - 6, TRUE);
    if (g_status)
        MoveWindow(g_status, 24, h - 40, w - 24 - 5 * 112 - 16, 28, TRUE);
    const int ids[] = {101, 102, 103, 104, 105};
    for (int i = 0; i < 5; i++) {
        HWND b = g_main ? GetDlgItem(g_main, ids[i]) : NULL;
        if (b) MoveWindow(b, w - 24 - (5 - i) * 112 + 8, h - 42, 104, 34, TRUE);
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
            t.top += 48;
            rx_draw_text(dc,
                rx_tr(L"把封面圖放進 Info 資料夾（與遊戲目錄同名的 .jpg）",
                      L"Put a cover .jpg in Info (same name as the game folder)",
                      L"Info フォルダに同名の .jpg カバーを入れてください"),
                t, RX_MUTED, g_font_sub, DT_CENTER | DT_SINGLELINE);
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
    RECT header = {0, 0, rc.right, 64};
    rx_fill(dc, &header, g_br_header);
    RECT footer = {0, rc.bottom - 48, rc.right, rc.bottom};
    rx_fill(dc, &footer, g_br_header);
    rx_draw_text(dc, L"RetroX68K", (RECT){28, 4, 420, 42}, RX_GOLD,
                 g_font_title, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    rx_draw_text(dc,
                 rx_tr(L"neetan fork · 感謝 neetandev",
                       L"neetan fork · thanks to neetandev",
                       L"neetan fork · neetandev に感謝"),
                 (RECT){30, 40, 420, 62}, RX_MUTED, g_font_sub,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    wchar_t right[128];
    _snwprintf(right, 128, L"%d %s　F1 %s　F2 %s　F3 %s", g_ngames,
               rx_tr(L"款", L"games", L"本"),
               rx_tr(L"說明", L"Help", L"ヘルプ"),
               rx_tr(L"設定", L"Settings", L"設定"),
               rx_next_lang_label());
    rx_draw_text(dc, right, (RECT){rc.right - 580, 16, rc.right - 28, 52},
                 RX_MUTED, g_font_head,
                 DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    RECT lp = {g_rc_list.left - 8, g_rc_list.top - 8,
               g_rc_list.right + 8, g_rc_list.bottom + 8};
    rx_fill(dc, &lp, g_br_panel);
    RECT rp = {g_rc_right.left - 8, g_rc_right.top - 8,
               g_rc_right.right + 8, g_rc_right.bottom + 8};
    rx_fill(dc, &rp, g_br_panel);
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
   badge at the right says 可玩/缺媒體/未就緒), second line in player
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
    RECT nr = {d->rcItem.left + 14, d->rcItem.top + 6,
               d->rcItem.left + 74, d->rcItem.top + 38};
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
    RECT br = {d->rcItem.right - 12 - (bs.cx + 22), d->rcItem.top + 8,
               d->rcItem.right - 12, d->rcItem.top + 34};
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
    RECT tr = {d->rcItem.left + 78, d->rcItem.top + 4,
               br.left - 10, d->rcItem.top + 38};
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
    RECT sr = {d->rcItem.left + 78, d->rcItem.top + 36,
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
        return rx_tr(L"泡泡龍（1990）：雙人同時遊玩，第二支手把是 2P。FM 音樂，無 MIDI。隱藏模式按住 OPT.1 輸入 sybubblun（虛擬鍵盤邊條上有特殊鍵）。",
                     L"Bubble Bobble (1990): two players at once, second pad is 2P. FM music, no MIDI. Hidden mode: hold OPT.1 and type sybubblun (special keys are on the virtual-keyboard bezel).",
                     L"バブルボブル（1990）：2人同時プレイ、2つ目のパッドが2P。FM音楽、MIDIなし。隠しモードはOPT.1を押しながら sybubblun と入力（特殊キーは仮想キーボードのベゼルにあります）。");
    if (rx_ieq(code, "GAROU_SP_X68K"))
        return rx_tr(L"餓狼傳說 Special（1994）：遊戲內音源選 SC-55，音樂送 SC-8850；FM 與語音並存是原版樣貌。MD 6 鍵手把，雙人對戰用第二支手把。",
                     L"Fatal Fury Special (1994): pick SC-55 in game and music goes to the SC-8850; FM and voices alongside are original. MD 6-button pad, second pad for versus.",
                     L"餓狼伝説SPECIAL（1994）：ゲーム内でSC-55を選ぶと音楽がSC-8850へ。FMと音声が並ぶのは原版仕様。MD 6ボタンパッド、対戦は2つ目のパッドで。");
    if (rx_ieq(code, "SF2CE_X68K"))
        return rx_tr(L"快打旋風II' Champion Edition（1993）：遊戲內音源選 MIDI，音樂送 SC-8850。CAPCOM 6 鍵：拳 X/Y/RB、腳 A/B/RT；進遊戲後在選項把搖桿模式選 CPSF-MD。標題淡入很暗，先等十秒。",
                     L"Street Fighter II' Champion Edition (1993): pick MIDI in game and music goes to the SC-8850. CAPCOM 6 buttons: punches X/Y/RB, kicks A/B/RT; set the pad mode to CPSF-MD in options. The title fade is dark - wait ten seconds.",
                     L"ストリートファイターII' チャンピオンエディション（1993）：ゲーム内でMIDIを選ぶと音楽がSC-8850へ。CAPCOM 6ボタン：パンチ X/Y/RB、キック A/B/RT。オプションでパッドモードをCPSF-MDに。タイトルは暗くフェードインするので10秒待ってください。");
    return rx_tr(L"X68000 遊戲。把自備映像放進遊戲目錄，Enter 開始；F1 有操作說明。",
                 L"An X68000 game. Put your own image in the game folder and press Enter; F1 has the controls.",
                 L"X68000のゲーム。自分のイメージをゲームフォルダに入れてEnterで開始。操作はF1へ。");
}
static const wchar_t *rx_accel_label(const char *mode) {
    if (rx_ieq(mode, "auto"))
        return rx_tr(L"自動 Warp（黑畫面快進）", L"Auto warp (black screens)",
                     L"自動ワープ（黒画面）");
    if (rx_ieq(mode, "boot"))
        return rx_tr(L"開機 Warp（開機黑畫面快進）", L"Boot warp (startup)",
                     L"起動ワープ（起動時の黒画面）");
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
            rx_tr(L"尚無遊戲。下一步：把自備磁碟映像放進 GAME\\<代號>\\ 遊戲目錄，再按 F5 重新掃描。\r\n本程式不含 ROM、磁碟或任何遊戲資產；引擎是 neetan fork，感謝 neetandev。",
                  L"No games yet. Next step: put your own disk images in a GAME\\<CODE>\\ folder and press F5 to rescan.\r\nNo ROMs, disks or game assets are included; the engine is a neetan fork, thanks to neetandev.",
                  L"まだゲームがありません。次の手順：自分のディスクイメージを GAME\\<CODE>\\ フォルダに入れてF5で再スキャン。\r\nROM・ディスク・ゲーム資産は含まれません。エンジンはneetan forkです。neetandevに感謝。"));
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
        /* Special controls only; the general key map lives in F1. */
        wchar_t controls[512];
        _snwprintf(controls, 512, L"%s",
            rx_mouse_capture_on(g)
                ? rx_tr(L"滑鼠類比（自動捕捉、左鍵射擊、右Ctrl+M 釋放）；Xbox 左搖桿／飛行搖桿也可，扳機射擊",
                        L"Analog mouse (auto-capture, left button fires, Right Ctrl+M releases); Xbox left stick / flight stick also work, trigger fires",
                        L"マウスアナログ（自動キャプチャ、左ボタン射撃、右Ctrl+Mで解放）。Xbox左スティック／フライトスティックも可、トリガーで射撃")
                : rx_ieq(g->joypad, "capcom6")
                      ? rx_tr(L"CAPCOM 6 鍵（拳 X/Y/RB、腳 A/B/RT）；遊戲選項搖桿模式選 CPSF-MD",
                              L"CAPCOM 6 (punches X/Y/RB, kicks A/B/RT); set pad mode CPSF-MD in options",
                              L"CAPCOM 6（パンチ X/Y/RB、キック A/B/RT）。オプションでパッドモードをCPSF-MDに")
                      : rx_ieq(g->joypad, "md6")
                            ? rx_tr(L"MD 6 鍵手把；雙人對戰用第二支手把",
                                    L"MD 6-button pad; second pad for versus",
                                    L"MD 6ボタンパッド。対戦は2つ目のパッドで")
                            : rx_tr(L"手把／方向鍵+Z/X（一般操作見 F1）",
                                    L"Pad / arrows+Z/X (general keys in F1)",
                                    L"パッド／方向キー+Z/X（一般操作はF1へ）"));
        if (rx_virtual_keyboard_on(g, &g_set)) {
            size_t cn = wcslen(controls);
            _snwprintf(controls + cn, 512 - cn, L"%s",
                rx_tr(L"；虛擬日文鍵盤在全螢幕邊條（右Ctrl+K，F11=XF1）",
                      L"; virtual Japanese keyboard on the fullscreen bars (Right Ctrl+K, F11=XF1)",
                      L"；仮想日本語キーボードは全画面ベゼルに（右Ctrl+K、F11=XF1）"));
        }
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
                rx_tr(L"缺媒體 — 下一步：把自備映像放進 GAME\\%s\\，再按 F5 重新掃描",
                      L"No media - next step: put your own image in GAME\\%s\\, then press F5 to rescan",
                      L"メディアなし — 次の手順：自分のイメージを GAME\\%s\\ に入れてF5で再スキャン"),
                wcode);
        else if (g->status_reason == RX_SR_ENGINE)
            _snwprintf(start_line, 640, L"%s",
                rx_tr(L"未就緒 — 下一步：把 engines\\neetan.exe 放回 engines\\ 資料夾，再按 F5",
                      L"Not ready - next step: put engines\\neetan.exe back in the engines\\ folder, then press F5",
                      L"未準備 — 次の手順：engines\\neetan.exe を engines\\ フォルダに戻してF5"));
        else if (g->status_reason == RX_SR_BIOS)
            _snwprintf(start_line, 640, L"%s",
                rx_tr(L"未就緒 — 下一步：自備 BIOS 放進 engines\\roms\\x68k\\ 後按 F5（按 Enter 會列出缺哪些 ROM）",
                      L"Not ready - next step: put your BIOS in engines\\roms\\x68k\\ and press F5 (Enter lists the missing ROMs)",
                      L"未準備 — 次の手順：BIOSを engines\\roms\\x68k\\ に入れてF5（Enterで不足ROMを表示）"));
        else if (g->status_reason == RX_SR_MT32)
            _snwprintf(start_line, 640, L"%s",
                rx_tr(L"未就緒 — 下一步：自備 MT-32 ROM 放進 engines\\roms\\mt32\\ 後按 F5，或在 F2 把 MIDI 模式改回 external",
                      L"Not ready - next step: put your MT-32 ROMs in engines\\roms\\mt32\\ and press F5, or set MIDI mode back to external in F2",
                      L"未準備 — 次の手順：MT-32 ROMを engines\\roms\\mt32\\ に入れてF5、またはF2でMIDIモードをexternalに戻す"));
        else
            _snwprintf(start_line, 640,
                rx_tr(L"未就緒 — 下一步：補齊缺少的媒體檔到 GAME\\%s\\ 後按 F5（按 Enter 會列出缺檔）",
                      L"Not ready - next step: add the missing media file to GAME\\%s\\ and press F5 (Enter lists what is missing)",
                      L"未準備 — 次の手順：不足メディアを GAME\\%s\\ に補ってF5（Enterで不足ファイルを表示）"),
                wcode);
        /* Mount status + predicted Human68k drive letters: boot device is
           always A:; floppy boot => FDD A:/B:, HDD C:..; HDD boot =>
           HDD A:/B:, FDD C:/D:. CD letter follows, driver-dependent. */
        wchar_t mounts[2048]; mounts[0]=0;
        {
            int hdd_boot = !g->ndisk && g->nhdd;
            char letters[5];
            rx_predict_letters(hdd_boot, letters);
            wchar_t lbuf[5][4];
            for (int k = 0; k < 5; k++)
                _snwprintf(lbuf[k], 4, L"%c:", letters[k]);
            const wchar_t *fd1 = lbuf[0], *fd2 = lbuf[1];
            const wchar_t *hd1 = lbuf[2], *hd2 = lbuf[3];
            wchar_t f1[512]=L"-",f2[512]=L"-",h1[512]=L"-",h2[512]=L"-",cd[512]=L"-";
            if (g->ndisk>0) rx_wide(g->disks[0],f1,512);
            if (g->ndisk>1) rx_wide(g->disks[1],f2,512);
            if (g->hdd_present[0]) rx_wide(g->hdds[0],h1,512);
            if (g->hdd_present[1]) rx_wide(g->hdds[1],h2,512);
            if (g->ncd>0) rx_wide(g->cds[0],cd,512);
            _snwprintf(mounts,2048,
              L"\r\n%s FD1[%s]=%s FD2[%s]=%s HDD1[%s]=%s HDD2[%s]=%s CD=%s (%s RightCtrl+1/2/3)",
              rx_tr(L"掛載",L"Mounts",L"マウント"),fd1,f1,fd2,f2,hd1,h1,hd2,h2,cd,
              rx_tr(L"換片",L"swap",L"交換"));
            char hd_path[RX_PATH], hd_mode[16];
            if (rx_hostdir_resolve(g, &g_set, hd_path, sizeof hd_path,
                                   hd_mode, sizeof hd_mode)) {
                wchar_t whd[512], wmode[64], wmach[64];
                rx_wide(hd_path, whd, 512);
                rx_wide(hd_mode, wmode, 64);
                rx_wide(rx_effective_machine(g, &g_set), wmach, 64);
                size_t mn = wcslen(mounts);
                _snwprintf(mounts + mn, 2048 - mn,
                  L"\r\nHostDir[%s]=%s (%s, %s SCSI HDD2; %s)",
                  hd2, whd, wmode, wmach,
                  rx_tr(L"固定目錄同步成資料盤，原目錄不直接掛載；開機盤須 SCSI 格式或系統軟碟",
                        L"fixed folder synced to a data disk, never mounted directly; boot disk must be SCSI-format or a system floppy",
                        L"固定フォルダをデータディスクへ同期、直接マウントしない。起動ディスクはSCSI形式かシステムFD"));
            }
        }
        /* Detail leads with three lines (can it start / music /
           special controls); intro next; mount counts and the rest
           are small print at the end, general keys stay in F1. */
        wchar_t wmach[64];
        rx_wide(rx_effective_machine(g, &g_set), wmach, 64);
        _snwprintf(buf, 8192,
                   L"%s：%s\r\n%s：%s\r\n%s：%s\r\n\r\n%s\r\n\r\n"
                   L"%s FD×%d HDD×%d CD×%d · %s %s · %s %s · %s %s%s",
                   rx_tr(L"能不能啟動", L"Can it start", L"起動できるか"),
                   start_line,
                   rx_tr(L"音樂", L"Music", L"音楽"), sound,
                   rx_tr(L"特別操作", L"Special controls", L"特別操作"),
                   controls, desc,
                   rx_tr(L"掛載數", L"Mounts", L"マウント数"),
                   g->ndisk, g->nhdd, g->ncd,
                   rx_tr(L"載入加速", L"Load accel", L"ロード加速"),
                   rx_accel_label(rx_effective_load_accel(g, &g_set)),
                   rx_tr(L"存檔", L"Save data", L"セーブ"),
                   g->has_save ? rx_tr(L"有", L"yes", L"あり")
                               : rx_tr(L"無", L"none", L"なし"),
                   rx_tr(L"機型", L"Model", L"機種"), wmach, mounts);
    }
    SetWindowTextW(g_detail, buf);
    rx_cover_reload();
    if (g_main) InvalidateRect(g_main, NULL, FALSE);
    wchar_t st[512];
    if (g_notice[0])
        _snwprintf(st, 512, L"%s", g_notice);
    else
        _snwprintf(st, 512,
               rx_tr(L"↑↓選擇　Enter啟動　F1說明　F2設定　F3 %s　F5重新掃描　Esc離開",
                     L"Up/Down select  Enter start  F1 help  F2 settings  F3 %s  F5 rescan  Esc quit",
                     L"↑↓選択　Enter開始　F1ヘルプ　F2設定　F3 %s　F5再スキャン　Esc終了"),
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
        int visible = (g_rc_list.bottom - g_rc_list.top) / 58;
        if (visible < 1) visible = 1;
        int top = g_set.last_scroll;
        if (top > sel) top = sel;
        if (top < sel - visible + 1) top = sel - visible + 1;
        if (top < 0) top = 0;
        SendMessageW(g_list, LB_SETTOPINDEX, top, 0);
    }
    rx_refresh_detail();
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
    /* HostDir: scan the fixed folder and build/refresh the HDD2 data
       disk before any media/BIOS gate, so failures name the folder
       instead of launching without the music library. Building can
       take a moment for a large library; say so in the status line. */
    {
        char hd_path[RX_PATH], hd_mode[16];
        if (rx_hostdir_resolve(g, &g_set, hd_path, sizeof hd_path,
                               hd_mode, sizeof hd_mode)) {
            if (g_status) {
                SetWindowTextW(g_status, rx_tr(
                    L"HostDir 同步中（掃描固定目錄、必要時重建 HDD2 資料盤）…",
                    L"HostDir syncing (scanning folder, rebuilding HDD2 if changed)...",
                    L"HostDir同期中（フォルダ走査、必要ならHDD2再構築）…"));
                UpdateWindow(g_status);
            }
            static char hd_report[8192];
            hd_report[0] = 0;
            if (!rx_hostdir_prepare(g_root, g, &g_set, hd_report,
                                    sizeof hd_report)) {
                static wchar_t wmsg[8192];
                rx_wide(hd_report, wmsg, 8192);
                MessageBoxW(g_main, wmsg, L"RetroX68K HostDir",
                            MB_ICONWARNING);
                rx_refresh_detail();
                return;
            }
        }
    }
    rx_refresh_hdds(g); /* any .hdf in the folder, whatever its name */
    if (!g->ndisk && !g->nhdd && !g->ncd) {
        MessageBoxW(g_main,
            L"此遊戲目錄尚無可用媒體。請放入自備合法軟碟映像"
            L"（.dim/.xdf/.hdm/.d88）或 X68000 .hdf 硬碟映像後按 F5。\n"
            L".hdi 是 PC-98 格式、.hds 是 SCSI 映像，目前都不會傳給引擎；"
            L"惡魔城不需要 HDD，兩片 DIM 即可。",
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
                         "缺媒體檔：%s\n", g->disks[j]);
            }
        for (int j = 0; j < RX_MAX_HDDS; j++)
            if (g->hdd_present[j] && !rx_file_exists(g->hdds[j])) {
                size_t n = strlen(missing_media);
                snprintf(missing_media + n, sizeof missing_media - n,
                         "缺媒體檔：%s\n", g->hdds[j]);
            }
        if (missing_media[0]) {
            size_t n = strlen(missing_media);
            snprintf(missing_media + n, sizeof missing_media - n,
                     "請把自備合法映像複本放入 GAME\\%s\\ 後按 F5（.hdf 任意檔名皆可，不必改名）。"
                     "HDF 先備份、用複本掛載（write-through）。", g->code);
            static wchar_t wmsg[4096];
            rx_wide(missing_media, wmsg, 4096);
            MessageBoxW(g_main, wmsg, L"RetroX68K 缺媒體", MB_ICONWARNING);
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
        _snwprintf(msg, RX_COMMAND + 512, L"啟動失敗（錯誤 %lu）：\n%s",
                   GetLastError(), wcmd);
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
        char hd_path[RX_PATH], hd_mode[16];
        if (rx_hostdir_resolve(g, &g_set, hd_path, sizeof hd_path,
                               hd_mode, sizeof hd_mode) &&
            rx_ieq(hd_mode, "readwrite")) {
            /* Readwrite: wait for the engine to exit (pumping messages
               so the launcher stays responsive; main window disabled so
               it cannot be closed mid-writeback), then write guest
               changes back with backups and report them. */
            if (g_main) EnableWindow(g_main, FALSE);
            if (g_status) {
                SetWindowTextW(g_status, rx_tr(
                    L"HostDir readwrite：遊戲結束後自動寫回變更（先備份）…",
                    L"HostDir readwrite: changes write back with backups when the game exits...",
                    L"HostDir readwrite：終了時に変更を書き戻します（バックアップ付き）…"));
                UpdateWindow(g_status);
            }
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
            int wok = rx_hostdir_writeback_after(
                g_root, g, &g_set, hd_report, sizeof hd_report, &changed);
            if (g_main) EnableWindow(g_main, TRUE);
            if (!wok || changed || hd_report[0]) {
                static wchar_t wmsg[8192];
                if (!hd_report[0])
                    rx_copy(hd_report, sizeof hd_report,
                            "HostDir writeback: no guest changes.\n");
                rx_wide(hd_report, wmsg, 8192);
                MessageBoxW(g_main, wmsg, L"RetroX68K HostDir writeback",
                            wok ? MB_ICONINFORMATION : MB_ICONWARNING);
            }
            rx_refresh_detail();
        }
    }
    CloseHandle(pi.hProcess);
}
/* --- Mount-info second window (child process) ---
   Spawned by rx_launch as: RetroX68K.exe --mount-child <portfile>
   <engine pid> <title> <game dir> <machine>. It owns only this
   window: closing it exits the child and never touches the game;
   when the engine process ends the window closes itself. All media
   changes go through the engine IPC channel (127.0.0.1, token from
   the port file); FD1/FD2/CD can eject/change, HDD1/HDD2 are
   status-only (write-through images must not swap mid-game). */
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
static int g_mw_connected = 0;
static int g_mw_wait_ticks = 0;
static HWND g_mw_header, g_mw_note;
static HWND g_mw_slot_label[5], g_mw_path_ctl[5], g_mw_state_ctl[5];
static HWND g_mw_eject_btn[5], g_mw_change_btn[5];
static const char *const g_mw_slot_keys[5] = {"fd1", "fd2", "hdd1", "hdd2", "cd"};
static const wchar_t *const g_mw_slot_names[5] = {L"FD1", L"FD2", L"HDD1", L"HDD2", L"CD"};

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
/* One IPC request on a fresh connection: auth, then the command.
   Returns 1 and the reply line (no newline) on transport success;
   the reply itself may start with "err ". */
static int rx_mw_ipc(const char *command, char *reply, size_t cap) {
    if (!g_mw_port) return 0;
    SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) return 0;
    DWORD timeout_ms = 2500;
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
    char buf[8192];
    size_t used = 0;
    if (connect(sock, (struct sockaddr *)&addr, sizeof addr) == 0) {
        char auth[192];
        snprintf(auth, sizeof auth, "auth %s\n", g_mw_token);
        if (send(sock, auth, (int)strlen(auth), 0) != SOCKET_ERROR) {
            /* Read the auth reply line, then send the command and
               read its reply line; keep any over-read bytes. */
            int lines = 0;
            char cmd_line[RX_PATH + 64];
            snprintf(cmd_line, sizeof cmd_line, "%s\n", command);
            while (used < sizeof buf - 1) {
                int got = recv(sock, buf + used,
                               (int)(sizeof buf - 1 - used), 0);
                if (got <= 0) break;
                used += (size_t)got;
                buf[used] = 0;
                char *nl = strchr(buf, '\n');
                if (!nl) continue;
                if (lines == 0) {
                    if (strncmp(buf, "ok auth", 7) != 0) break;
                    lines = 1;
                    size_t rest = used - (size_t)(nl + 1 - buf);
                    memmove(buf, nl + 1, rest);
                    used = rest;
                    buf[used] = 0;
                    if (send(sock, cmd_line, (int)strlen(cmd_line), 0) ==
                        SOCKET_ERROR)
                        break;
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
    return ok;
}
static void rx_mw_set_text(HWND ctl, const wchar_t *text) {
    wchar_t current[1024];
    GetWindowTextW(ctl, current, 1024);
    if (wcscmp(current, text)) SetWindowTextW(ctl, text);
}
static void rx_mw_refresh(void) {
    if (!g_mw_port && !rx_mw_read_port_file()) {
        g_mw_wait_ticks++;
        rx_mw_set_text(g_mw_header,
            g_mw_wait_ticks > 30
                ? rx_tr(L"連不上引擎 IPC（掛載視窗無法操作，遊戲不受影響）",
                        L"Cannot reach the engine IPC (mount window inactive; the game is unaffected)",
                        L"エンジンIPCに接続できません（ゲームには影響なし）")
                : rx_tr(L"連線中…（等待引擎開啟掛載通道）",
                        L"Connecting... (waiting for the engine mount channel)",
                        L"接続中…（エンジンのマウントチャネル待ち）"));
        return;
    }
    char reply[8192];
    if (!rx_mw_ipc("status", reply, sizeof reply)) {
        g_mw_connected = 0;
        rx_mw_set_text(g_mw_header,
            rx_tr(L"引擎未回應（遊戲可能已結束或忙碌中）",
                  L"Engine not responding (ended or busy)",
                  L"エンジンが応答しません（終了または処理中）"));
        return;
    }
    char boot[16];
    static char paths[5][RX_PATH];
    if (!rx_parse_ipc_status(reply, boot, sizeof boot, paths)) return;
    g_mw_connected = 1;
    rx_copy(g_mw_boot, sizeof g_mw_boot, boot);
    for (int i = 0; i < 5; i++)
        rx_copy(g_mw_paths[i], RX_PATH, paths[i]);
    int hdd_boot = !strcmp(boot, "hdd1");
    int known_boot = hdd_boot || !strcmp(boot, "fd1");
    char letters[5];
    rx_predict_letters(hdd_boot, letters);
    wchar_t title_w[256], header[1024];
    rx_wide(g_mw_title, title_w, 256);
    {
        wchar_t machine_w[64];
        rx_wide(g_mw_machine, machine_w, 64);
        _snwprintf(header, 1024, L"%s　%s：%s　%s：%s",
            title_w,
            rx_tr(L"開機碟", L"Boot", L"起動ドライブ"),
            hdd_boot ? L"HDD1" : known_boot ? L"FD1" : L"?",
            rx_tr(L"機型", L"Model", L"機種"), machine_w);
    }
    rx_mw_set_text(g_mw_header, header);
    for (int i = 0; i < 5; i++) {
        int mounted = strcmp(g_mw_paths[i], "-") != 0;
        int is_hdd = i == 2 || i == 3;
        wchar_t label[64];
        if (known_boot && i < 4)
            _snwprintf(label, 64, L"%s [%c:]", g_mw_slot_names[i], letters[i]);
        else if (i == 4)
            _snwprintf(label, 64, L"CD [?:]");
        else
            _snwprintf(label, 64, L"%s [-:]", g_mw_slot_names[i]);
        rx_mw_set_text(g_mw_slot_label[i], label);
        wchar_t path_w[RX_PATH];
        rx_wide(mounted ? g_mw_paths[i] : "-", path_w, RX_PATH);
        rx_mw_set_text(g_mw_path_ctl[i], path_w);
        rx_mw_set_text(g_mw_state_ctl[i],
            is_hdd
                ? (mounted
                       ? rx_tr(L"已掛載・write-through（停機後更換）",
                               L"Mounted, write-through (change after stopping)",
                               L"マウント中・write-through（停止後に交換）")
                       : rx_tr(L"未掛載", L"Empty", L"未マウント"))
                : (mounted ? rx_tr(L"已掛載", L"Mounted", L"マウント中")
                           : rx_tr(L"未掛載", L"Empty", L"未マウント")));
        if (!is_hdd) {
            EnableWindow(g_mw_eject_btn[i], mounted);
            rx_mw_set_text(g_mw_change_btn[i],
                mounted ? rx_tr(L"更換…", L"Change...", L"交換…")
                        : rx_tr(L"插入…", L"Insert...", L"挿入…"));
        }
    }
}
static void rx_mw_show_error(const char *reply) {
    wchar_t w[1024];
    rx_wide(reply, w, 1024);
    MessageBoxW(g_mw, w,
                rx_tr(L"掛載操作失敗", L"Mount operation failed",
                      L"マウント操作に失敗"),
                MB_ICONWARNING);
}
static void rx_mw_eject(int slot) {
    char command[64], reply[8192];
    snprintf(command, sizeof command, "eject %s", g_mw_slot_keys[slot]);
    if (!rx_mw_ipc(command, reply, sizeof reply))
        rx_mw_show_error("err no connection to the engine");
    else if (strncmp(reply, "ok", 2) != 0)
        rx_mw_show_error(reply);
    rx_mw_refresh();
}
static void rx_mw_change(int slot) {
    wchar_t file_w[RX_PATH] = L"";
    wchar_t dir_w[RX_PATH];
    rx_wide(g_mw_dir, dir_w, RX_PATH);
    OPENFILENAMEW ofn;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = g_mw;
    ofn.lpstrFile = file_w;
    ofn.nMaxFile = RX_PATH;
    ofn.lpstrInitialDir = dir_w[0] ? dir_w : NULL;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (slot == 4) {
        ofn.lpstrFilter =
            L"CD image (*.iso;*.cue)\0*.iso;*.cue\0All files (*.*)\0*.*\0";
        ofn.lpstrTitle = rx_tr(L"選擇 CD 映像（未實測）",
                               L"Choose a CD image (untested)",
                               L"CDイメージを選択（未検証）");
    } else {
        ofn.lpstrFilter =
            L"Floppy image (*.dim;*.xdf;*.hdm;*.d88;*.2hd;*.img)\0"
            L"*.dim;*.xdf;*.hdm;*.d88;*.2hd;*.img\0All files (*.*)\0*.*\0";
        ofn.lpstrTitle = rx_tr(L"選擇軟碟映像", L"Choose a floppy image",
                               L"フロッピーイメージを選択");
    }
    if (!GetOpenFileNameW(&ofn)) return; /* cancelled: nothing changes */
    char path[RX_PATH];
    rx_from_wide(file_w, path, sizeof path);
    char command[RX_PATH + 64], reply[8192];
    snprintf(command, sizeof command, "mount %s %s",
             g_mw_slot_keys[slot], path);
    if (!rx_mw_ipc(command, reply, sizeof reply))
        rx_mw_show_error("err no connection to the engine");
    else if (strncmp(reply, "ok", 2) != 0)
        rx_mw_show_error(reply);
    rx_mw_refresh();
}
static LRESULT CALLBACK rx_mw_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        rx_fill(dc, &rc, g_br_bg);
        RECT header = {0, 0, rc.right, 64};
        rx_fill(dc, &header, g_br_header);
        rx_draw_text(dc,
            rx_tr(L"掛載資訊", L"Mounts", L"マウント"),
            (RECT){28, 10, rc.right - 28, 56}, RX_GOLD, g_font_title,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        return rx_ctlcolor((HDC)wp, (HWND)lp);
    case WM_DRAWITEM:
        rx_draw_button((DRAWITEMSTRUCT *)lp);
        return TRUE;
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id >= 210 && id < 215) rx_mw_eject(id - 210);
        else if (id >= 220 && id < 225) rx_mw_change(id - 220);
        return 0;
    }
    case WM_TIMER:
        if (!rx_mw_engine_alive()) {
            DestroyWindow(h);
            return 0;
        }
        rx_mw_refresh();
        return 0;
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        KillTimer(h, 1);
        rx_remove_file(g_mw_port_file);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
static int rx_mount_child_main(const char *port_file, DWORD engine_pid,
                               const char *title, const char *game_dir,
                               const char *machine) {
    rx_copy(g_mw_port_file, sizeof g_mw_port_file, port_file);
    g_mw_engine_pid = engine_pid;
    rx_copy(g_mw_title, sizeof g_mw_title, title);
    rx_copy(g_mw_dir, sizeof g_mw_dir, game_dir);
    rx_copy(g_mw_machine, sizeof g_mw_machine, machine);
    for (int i = 0; i < 5; i++) rx_copy(g_mw_paths[i], RX_PATH, "-");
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
    g_mw = CreateWindowExW(WS_EX_DLGMODALFRAME, L"RetroX68KMounts",
        rx_tr(L"掛載資訊 / Mounts / マウント",
              L"Mounts / 掛載資訊 / マウント",
              L"マウント / 掛載資訊 / Mounts"),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 900, 620, NULL, NULL,
        GetModuleHandleW(NULL), NULL);
    if (!g_mw) return 1;
    g_mw_header = CreateWindowW(L"STATIC", L"",
        WS_CHILD | WS_VISIBLE, 28, 76, 844, 30, g_mw, NULL, NULL, NULL);
    SendMessageW(g_mw_header, WM_SETFONT, (WPARAM)g_font_head, TRUE);
    for (int i = 0; i < 5; i++) {
        int y = 122 + i * 76;
        int is_hdd = i == 2 || i == 3;
        g_mw_slot_label[i] = CreateWindowW(L"STATIC", g_mw_slot_names[i],
            WS_CHILD | WS_VISIBLE, 28, y, 110, 30, g_mw, NULL, NULL, NULL);
        SendMessageW(g_mw_slot_label[i], WM_SETFONT,
                     (WPARAM)g_font_list, TRUE);
        g_mw_path_ctl[i] = CreateWindowW(L"STATIC", L"-",
            WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP | SS_ENDELLIPSIS,
            148, y, 452, 30, g_mw, NULL, NULL, NULL);
        SendMessageW(g_mw_path_ctl[i], WM_SETFONT,
                     (WPARAM)g_font_detail, TRUE);
        g_mw_state_ctl[i] = CreateWindowW(L"STATIC", L"",
            WS_CHILD | WS_VISIBLE, 148, y + 32, 452, 26, g_mw, NULL,
            NULL, NULL);
        SendMessageW(g_mw_state_ctl[i], WM_SETFONT,
                     (WPARAM)g_font_sub, TRUE);
        if (is_hdd) {
            g_mw_eject_btn[i] = CreateWindowW(L"BUTTON",
                rx_tr(L"停機後更換", L"Change after stopping",
                      L"停止後に交換"),
                WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                616, y, 256, 40, g_mw, (HMENU)(LONG_PTR)(210 + i),
                NULL, NULL);
            EnableWindow(g_mw_eject_btn[i], FALSE);
            g_mw_change_btn[i] = NULL;
        } else {
            g_mw_eject_btn[i] = CreateWindowW(L"BUTTON",
                rx_tr(L"退片", L"Eject", L"イジェクト"),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                616, y, 120, 40, g_mw, (HMENU)(LONG_PTR)(210 + i),
                NULL, NULL);
            g_mw_change_btn[i] = CreateWindowW(L"BUTTON",
                rx_tr(L"更換…", L"Change...", L"交換…"),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                752, y, 120, 40, g_mw, (HMENU)(LONG_PTR)(220 + i),
                NULL, NULL);
        }
    }
    g_mw_note = CreateWindowW(L"STATIC",
        rx_tr(L"字母為依開機碟推算的預測值（開機碟永遠 A:）；分割數與驅動程式可能再推後。換片不改字母。CD 字母由驅動決定、CD 掛載未實測。關閉此視窗不影響遊戲；遊戲內換片仍可用 RightCtrl+1/2/3，兩邊同步。",
              L"Letters are predicted from the boot device (always A:); partitions and drivers can push them further. Swapping media never reassigns letters. The CD letter is driver-decided and CD mounting is untested. Closing this window does not affect the game; RightCtrl+1/2/3 still works in-game and stays in sync.",
              L"ドライブ文字は起動ドライブからの予測値です（起動ドライブは常にA:）。パーティションやドライバで後ろにずれる場合があります。交換で文字は変わりません。CDの文字はドライバ依存で、CDマウントは未検証です。このウィンドウを閉じてもゲームに影響しません。RightCtrl+1/2/3も併用でき同期します。"),
        WS_CHILD | WS_VISIBLE, 28, 512, 844, 72, g_mw, NULL, NULL, NULL);
    SendMessageW(g_mw_note, WM_SETFONT, (WPARAM)g_font_sub, TRUE);
    ShowWindow(g_mw, SW_SHOW);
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

/* --- F1 help window (dark, synced with RetroDOS/RetroClab98) --- */
static HWND g_f1, g_f1_edit;
static LRESULT CALLBACK rx_child_key_proc(HWND h, UINT m, WPARAM wp,
                                          LPARAM lp) {
    WNDPROC orig = (WNDPROC)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (m == WM_KEYDOWN && (wp == VK_ESCAPE || wp == VK_F1)) {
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
static const wchar_t *rx_help_text(void) {
    return rx_tr(
    L"RetroX68K — neetan fork，感謝 neetandev（原作引擎）。本程式不含 ROM、磁碟或任何遊戲資產，全部自備。\r\n\r\n"
    L"選單操作：↑↓ 選擇、Enter 啟動、F1 說明、F2 設定、F3 語言（繁體中文→English→日本語循環，寫回 RetroX68K.ini 並立即重繪；文字立即生效，字體下次啟動套用）、F5 重新掃描、Esc 離開。選單會記住上次選擇與捲動位置（ini 的 LastGame/LastScroll）。\r\n"
    L"清單徽章：可玩＝媒體、引擎、BIOS（mt32 模式另含 MT-32 ROM）都齊；缺媒體＝把自備映像放進 GAME\\<代號>\\ 後按 F5；未就緒＝右側「能不能啟動」會寫下一步。標題不再灰掉猜測。\r\n"
    L"目錄：GAME 遊戲目錄放自備映像（軟碟 .dim/.xdf/.hdm/.d88，或 .hdf 硬碟，任意檔名、子資料夾一層也可）；Info 放標題/介紹/封面（同名 .jpg）。\r\n"
    L"BIOS 自備放 engines\\roms\\x68k\\（IPL + CGROM；SUPER/XVI 另需 SCSI ROM）。MT-32 ROM 放 engines\\roms\\mt32\\。\r\n"
    L".hds 是 SCSI 映像：需 SUPER/XVI 機型與對應 SCSI ROM，目前不直接掛載；.hdi 是 PC-98 格式，不支援。HDF 是 write-through，先備份、用複本。\r\n\r\n"
    L"遊戲操作：手把十字鍵/左搖桿方向、A=按鈕1、B=按鈕2；無手把方向鍵+Z/X。右Ctrl+1/2 換片、右Ctrl+Enter 或 Alt+Enter 全螢幕、右Ctrl+M 滑鼠捕捉、右Ctrl+H 引擎清單、右Ctrl+C CRT、右Ctrl+S 縮放。F11 是 X68K 的 XF1 鍵。\r\n"
    L"Human68k 介面可直接用實體鍵盤打字（英文/數字）；日文特殊鍵開 F2 虛擬鍵盤（開發中，預設關，全螢幕左右邊條出現，右Ctrl+K 開關；開啟時金手指停用）。\r\n"
    L"After Burner II 是滑鼠遊戲：自動捕捉、左鍵射擊；Xbox 左搖桿與飛行搖桿也可飛，扳機射擊。\r\n"
    L"快打 CAPCOM 6：拳 X/Y/RB、腳 A/B/RT，遊戲選項搖桿模式選 CPSF-MD。\r\n\r\n"
    L"載入加速（F2 下拉）：關／自動 Warp（黑畫面隨時快進）／開機 Warp（只開機前幾分鐘，惡魔城預設）／Tab 手動（按住 Tab 快進）。加速期間音訊與 MIDI 靜音，畫面出現恢復原速。任何模式也可按住右Ctrl+F 快進。\r\n"
    L"惡魔城：兩片同時在線；音源選 3=SC-8850、2=MT-32、1=FM；黑畫面一至兩分鐘是原版正常。\r\n"
    L"MIDI（F2，Info 可逐款覆寫）：external=USB MIDI 送 SC-8850（餓狼/快打）；mt32=內建 Munt（惡魔城選 2）；off=FM（After Burner/泡泡龍）。\r\n"
    L"MIDI In（F2 下拉，預設 None=不開啟任何輸入裝置）：選你的 MIDI keyboard 後，Human68k sequencer／MMDSP 可錄音；選了輸入裝置就會安裝 MIDI 卡，即使 MIDI 模式是 off 或 mt32 也一樣。\r\n"
    L"濾鏡（F2）：original / bilinear / pixelart / crt，CRT 五參數掃描線/曲率/磷光罩/輝光/暗角。\r\n"
    L"掛載資訊第二視窗（F2 勾選；無 UI 直啟預設開，--no-mount-window 關、--mount-window 強制開）：FD1/FD2/HDD1/HDD2/CD 五槽與預測字母（開機碟永遠 A:），FD/CD 可退片/更換，HDD 停機後更換。關閉視窗不影響遊戲。\r\n"
    L"MMDSP/MDX HostDir：Info 寫 HostDir=D:\\MDX（固定目錄）後，啟動前同步成 saves\\<CODE>\\hostdir.hdf 掛 HDD2，機型強制 SUPER/XVI（SCSI），原目錄不直接掛載。HostDirMode=readonly 預設保護音樂庫；readwrite 結束後只寫回變更檔並先備份 .bak-日期。開機盤 HDD1 須 SCSI 格式 .hdf 或 Human68k 系統軟碟（SASI 開機盤在 SUPER 下開不了）。F2 可選全域 HostDirMode。",
    L"RetroX68K - a neetan fork, thanks to neetandev (original engine). No ROMs, disks or game assets are included; bring your own.\r\n\r\n"
    L"Menu keys: Up/Down select, Enter start, F1 help, F2 settings, F3 language (cycles 繁體中文/English/日本語, saved to RetroX68K.ini and repainted at once; text applies now, the font at next launch), F5 rescan, Esc quit. The menu remembers your last selection and scroll position (LastGame/LastScroll in the ini).\r\n"
    L"List badges: Playable = media, engine and BIOS (plus MT-32 ROMs in mt32 mode) are all present; No media = put your own image in GAME\\<CODE>\\ and press F5; Not ready = the \"Can it start\" line on the right gives the next step. Titles are no longer greyed out for guessing.\r\n"
    L"Folders: put your images in a GAME folder (floppies .dim/.xdf/.hdm/.d88, or .hdf hard disks, any filename, one subfolder deep); Info holds title/intro/cover (same-name .jpg).\r\n"
    L"BIOS goes in engines\\roms\\x68k\\ (IPL + CGROM; SUPER/XVI also need the SCSI ROM). MT-32 ROMs go in engines\\roms\\mt32\\.\r\n"
    L".hds is a SCSI image: it needs a SUPER/XVI model and its SCSI ROM and is not mounted directly yet; .hdi is PC-98, unsupported. HDF is write-through: back up and mount a copy.\r\n\r\n"
    L"In game: pad d-pad/left stick, A=button 1, B=button 2; keyboard arrows+Z/X. Right Ctrl+1/2 swap disks, Right Ctrl+Enter or Alt+Enter fullscreen, Right Ctrl+M mouse capture, Right Ctrl+H engine menu, Right Ctrl+C CRT, Right Ctrl+S scaling. F11 is the X68K XF1 key.\r\n"
    L"Human68k accepts typing on the physical keyboard; for Japanese special keys enable the F2 virtual keyboard (in development, off by default, fullscreen side bars, Right Ctrl+K toggles; cheats are disabled while on).\r\n"
    L"After Burner II is a mouse game: auto-capture, left button fires; Xbox left stick and flight sticks also fly it, trigger fires.\r\n"
    L"Street Fighter CAPCOM 6: punches X/Y/RB, kicks A/B/RT; set pad mode CPSF-MD in options.\r\n\r\n"
    L"Load acceleration (F2 dropdown): Off / Auto warp (any black screen) / Boot warp (first minutes only, Dracula default) / Manual (hold Tab). Audio and MIDI mute while warping; normal speed resumes when a picture appears. Right Ctrl+F fast-forwards in any mode.\r\n"
    L"Dracula: both disks online; sound menu 3=SC-8850, 2=MT-32, 1=FM; 1-2 minutes of black screen is original.\r\n"
    L"MIDI (F2, per-game Info override): external = USB MIDI to SC-8850 (Garou/SF2); mt32 = built-in Munt (Dracula picks 2); off = FM (After Burner/Bubble Bobble).\r\n"
    L"MIDI In (F2 dropdown, default None = no input device opened): pick your MIDI keyboard and Human68k sequencers/MMDSP can record; selecting an input installs the MIDI card even when MIDI mode is off or mt32.\r\n"
    L"Filters (F2): original / bilinear / pixelart / crt, with five CRT parameters (scanline/curvature/mask/glow/vignette).\r\n"
    L"Mount-info second window (F2 checkbox; direct launch defaults on, --no-mount-window off, --mount-window forces on): FD1/FD2/HDD1/HDD2/CD slots with predicted letters (boot device is always A:), FD/CD eject/change, HDD change after stopping. Closing it does not affect the game.\r\n"
    L"MMDSP/MDX HostDir: set HostDir=D:\\MDX in Info and the fixed folder syncs before launch to saves\\<CODE>\\hostdir.hdf on HDD2, forcing SUPER/XVI (SCSI); the folder itself is never mounted. HostDirMode=readonly (default) protects the library; readwrite writes back only changed files after a .bak-date backup. The HDD1 boot disk must be a SCSI-format .hdf or a Human68k system floppy (a SASI boot HDF cannot boot under SUPER). F2 picks the global HostDirMode.",
    L"RetroX68K — neetan fork、原作エンジンの neetandev に感謝。ROM・ディスク・ゲーム資産は含まれず、すべて自備です。\r\n\r\n"
    L"メニュー操作：↑↓選択、Enter開始、F1ヘルプ、F2設定、F3言語（繁體中文→English→日本語の循環、RetroX68K.iniに保存して即時再描画。文字は即時、フォントは次回起動時）、F5再スキャン、Esc終了。前回の選択とスクロール位置を記憶します（iniのLastGame/LastScroll）。\r\n"
    L"リストのバッジ：プレイ可能＝メディア・エンジン・BIOS（mt32モードではMT-32 ROMも）が揃っています。メディアなし＝自分のイメージを GAME\\<CODE>\\ に入れてF5。未準備＝右側の「起動できるか」に次の手順を表示。タイトルはグレーアウトしません。\r\n"
    L"フォルダ：GAMEのゲームフォルダに自分のイメージ（フロッピー .dim/.xdf/.hdm/.d88、または .hdf ハードディスク、任意のファイル名、サブフォルダ1階層まで）。Infoにタイトル/紹介/カバー（同名.jpg）。\r\n"
    L"BIOSは engines\\roms\\x68k\\（IPL + CGROM。SUPER/XVIはSCSI ROMも必要）。MT-32 ROMは engines\\roms\\mt32\\。\r\n"
    L".hdsはSCSIイメージ：SUPER/XVIと対応SCSI ROMが必要で、現在は直接マウントしません。.hdiはPC-98形式で未対応。HDFはwrite-throughなのでバックアップしてコピーをマウントしてください。\r\n\r\n"
    L"ゲーム操作：パッド十字キー/左スティック、A=ボタン1、B=ボタン2。キーボードは方向キー+Z/X。右Ctrl+1/2ディスク交換、右Ctrl+EnterまたはAlt+Enter全画面、右Ctrl+Mマウスキャプチャ、右Ctrl+Hエンジンメニュー、右Ctrl+C CRT、右Ctrl+Sスケーリング。F11はX68KのXF1キーです。\r\n"
    L"Human68kでは物理キーボードで入力できます。日本語特殊キーはF2の仮想キーボード（開発中、既定オフ、全画面の左右ベゼル、右Ctrl+Kで切替。有効時はチート無効）。\r\n"
    L"アフターバーナーIIはマウスゲーム：自動キャプチャ、左ボタン射撃。Xbox左スティックやフライトスティックでも操縦でき、トリガーで射撃。\r\n"
    L"ストリートファイター CAPCOM 6：パンチ X/Y/RB、キック A/B/RT。オプションでパッドモードをCPSF-MDに。\r\n\r\n"
    L"ロード加速（F2ドロップダウン）：オフ／自動ワープ（黒画面いつでも）／起動ワープ（最初の数分のみ、悪魔城の既定）／手動（Tab長押し）。ワープ中は音声とMIDIがミュートされ、画面が出ると通常速度に戻ります。どのモードでも右Ctrl+Fで早送りできます。\r\n"
    L"悪魔城：2枚同時オンライン。音源 3=SC-8850、2=MT-32、1=FM。1〜2分の黒画面は原版仕様です。\r\n"
    L"MIDI（F2、Infoで個別上書き可）：external=USB MIDIでSC-8850へ（餓狼/ストII）、mt32=内蔵Munt（悪魔城で2を選択）、off=FM（アフターバーナー/バブルボブル）。\r\n"
    L"MIDI In（F2ドロップダウン、既定 None＝入力デバイスを開かない）：MIDIキーボードを選ぶと Human68k のシーケンサー／MMDSP で録音できます。入力を選ぶと MIDIモードが off や mt32 でも MIDIカードが装着されます。\r\n"
    L"フィルター（F2）：original / bilinear / pixelart / crt。CRTは5パラメータ（走査線/曲率/マスク/グロー/ビネット）。\r\n"
    L"マウント情報ウィンドウ（F2チェック。直接起動は既定オン、--no-mount-windowでオフ、--mount-windowで強制オン）：FD1/FD2/HDD1/HDD2/CDの5スロットと予測ドライブ文字（起動ドライブは常にA:）。FD/CDは交換可能、HDDは停止後に交換。閉じてもゲームに影響しません。\r\n"
    L"MMDSP/MDX HostDir：Infoに HostDir=D:\\MDX と書くと、起動前に固定フォルダを saves\\<CODE>\\hostdir.hdf へ同期してHDD2にマウントし、機種はSUPER/XVI（SCSI）固定。フォルダ自体は直接マウントしません。HostDirMode=readonly（既定）でライブラリ保護、readwriteは終了時に変更分だけ .bak-日付 バックアップ付きで書き戻し。HDD1起動ディスクはSCSI形式.hdfかHuman68kシステムFDが必要（SASI起動HDFはSUPERで起動不可）。F2で全体のHostDirModeを選択。");
}
static LRESULT CALLBACK rx_f1_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        rx_fill(dc, &rc, g_br_bg);
        RECT header = {0, 0, rc.right, 64};
        rx_fill(dc, &header, g_br_header);
        rx_draw_text(dc, rx_tr(L"RetroX68K 說明（F1）", L"RetroX68K Help (F1)", L"RetroX68K ヘルプ（F1）"),
                     (RECT){28, 10, rc.right - 28, 56}, RX_GOLD,
                     g_font_title, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        rx_draw_text(dc, rx_tr(L"按 Esc / F1 返回選單，↑↓ 捲動", L"Esc / F1 back to menu, Up/Down scroll", L"Esc / F1でメニューへ、↑↓スクロール"),
                     (RECT){28, rc.bottom - 44, rc.right - 28, rc.bottom - 8},
                     RX_MUTED, g_font_ui,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SIZE:
        if (g_f1_edit)
            MoveWindow(g_f1_edit, 24, 84, LOWORD(lp) - 48,
                       HIWORD(lp) - 84 - 56, TRUE);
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
        EnableWindow(g_main, TRUE);
        SetForegroundWindow(g_main);
        SetFocus(g_list);
        g_f1 = NULL;
        g_f1_edit = NULL;
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}
static void rx_help(void) {
    if (g_f1) { SetForegroundWindow(g_f1); return; }
    static int registered = 0;
    if (!registered) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = rx_f1_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hbrBackground = g_br_bg;
        wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
        wc.lpszClassName = L"RetroX68KF1";
        RegisterClassW(&wc);
        registered = 1;
    }
    g_f1 = CreateWindowExW(WS_EX_DLGMODALFRAME, L"RetroX68KF1",
        rx_tr(L"RetroX68K 說明（F1）", L"RetroX68K Help (F1)", L"RetroX68K ヘルプ（F1）"),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME,
        CW_USEDEFAULT, CW_USEDEFAULT, 920, 700, g_main, NULL,
        GetModuleHandleW(NULL), NULL);
    g_f1_edit = CreateWindowExW(0, L"EDIT", rx_help_text(),
        WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL,
        24, 84, 872, 560, g_f1, NULL, NULL, NULL);
    SendMessageW(g_f1_edit, WM_SETFONT, (WPARAM)g_font_f1, TRUE);
    SendMessageW(g_f1_edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELPARAM(14, 14));
    rx_subclass_keys(g_f1_edit);
    EnableWindow(g_main, FALSE);
    ShowWindow(g_f1, SW_SHOW);
    SetFocus(g_f1_edit);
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
static HWND g_f2, g_f2_lang, g_f2_mode, g_f2_dev, g_f2_indev, g_f2_machine, g_f2_filter, g_f2_bezel, g_f2_vkbd, g_f2_accel, g_f2_mount, g_f2_hostdir;
static HWND g_f2_crt_scan, g_f2_crt_curve, g_f2_crt_mask, g_f2_crt_glow,
    g_f2_crt_vignette;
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
    if (next) SetFocus(next);
}
static LRESULT CALLBACK rx_f2_child_proc(HWND h, UINT m, WPARAM wp,
                                         LPARAM lp) {
    WNDPROC orig = (WNDPROC)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (m == WM_KEYDOWN) {
        int dropped = rx_f2_is_combo(h) &&
                      SendMessageW(h, CB_GETDROPPEDSTATE, 0, 0);
        if (wp == VK_ESCAPE && !dropped) {
            PostMessageW(GetParent(h), WM_CLOSE, 0, 0); /* cancel */
            return 0;
        }
        if (wp == VK_F2 || (wp == VK_RETURN && !dropped)) {
            PostMessageW(GetParent(h), WM_COMMAND, 1, 0); /* save */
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
        WS_VSCROLL, x, y, w, 320, g_f2, NULL, NULL, NULL);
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
        WS_VSCROLL, x, y, w, 320, g_f2, NULL, NULL, NULL);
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
static struct RxF2Row g_f2_rows[20];
static int g_f2_nrows = 0;
static void rx_f2_register(HWND label, HWND ctl, const wchar_t *base,
                           int kind, const wchar_t *def_text,
                           int def_index, int def_check) {
    if (g_f2_nrows >= 20) return;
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
static int rx_f2_group(int y, const wchar_t *text, int id) {
    HWND lbl = CreateWindowW(L"STATIC", text, WS_CHILD | WS_VISIBLE,
                             28, y, 600, 28, g_f2, (HMENU)(LONG_PTR)id,
                             NULL, NULL);
    SendMessageW(lbl, WM_SETFONT, (WPARAM)g_font_f2, TRUE);
    return y + 32;
}
static HWND rx_f2_label(int x, int y, int w, const wchar_t *text) {
    HWND lbl = CreateWindowW(L"STATIC", text, WS_CHILD | WS_VISIBLE,
                             x, y, w, 26, g_f2, NULL, NULL, NULL);
    SendMessageW(lbl, WM_SETFONT, (WPARAM)g_font_f2, TRUE);
    return lbl;
}
static LRESULT CALLBACK rx_f2_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        rx_fill(dc, &rc, g_br_bg);
        RECT header = {0, 0, rc.right, 64};
        rx_fill(dc, &header, g_br_header);
        rx_draw_text(dc, rx_tr(L"F2 設定", L"F2 Settings", L"F2 設定"), (RECT){28, 10, rc.right - 28, 56},
                     RX_GOLD, g_font_title,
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
        if (LOWORD(wp) == 1) { /* save */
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
            g_set.bezel = SendMessageW(g_f2_bezel, BM_GETCHECK, 0, 0) == BST_CHECKED;
            g_set.mount_window = SendMessageW(g_f2_mount, BM_GETCHECK, 0, 0) == BST_CHECKED;
            GetWindowTextW(g_f2_hostdir, w, 256);
            {
                char hm[64];
                rx_from_wide(w, hm, sizeof hm);
                rx_copy(g_set.host_dir_mode, sizeof g_set.host_dir_mode,
                        rx_ieq(hm, "readwrite") ? "readwrite" : "readonly");
            }
            g_set.virtual_keyboard = SendMessageW(g_f2_vkbd, BM_GETCHECK, 0, 0) == BST_CHECKED;
            {
                static const char *const langs[] = {"zh-TW", "en", "ja"};
                static const char *const accels[] = {"off", "auto", "boot",
                                                     "manual"};
                int li = (int)SendMessageW(g_f2_lang, CB_GETCURSEL, 0, 0);
                int ai = (int)SendMessageW(g_f2_accel, CB_GETCURSEL, 0, 0);
                if (li >= 0 && li < 3)
                    rx_copy(g_set.language, sizeof g_set.language, langs[li]);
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
            rx_settings_save(g_root, &g_set);
            DestroyWindow(h);
            return 0;
        }
        if (LOWORD(wp) == 2) { DestroyWindow(h); return 0; }
        if (HIWORD(wp) == CBN_SELCHANGE || HIWORD(wp) == BN_CLICKED)
            rx_f2_mark_refresh();
    }
    if (m == WM_CLOSE) { DestroyWindow(h); return 0; }
    if (m == WM_DESTROY) {
        EnableWindow(g_main, TRUE);
        SetForegroundWindow(g_main);
        SetFocus(g_list);
        g_f2 = NULL;
        rx_refresh_buttons();
        SetWindowTextW(g_main, L"RetroX68K — neetan fork");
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
        registered = 1;
    }
    g_f2 = CreateWindowExW(WS_EX_DLGMODALFRAME, L"RetroX68KF2",
        rx_tr(L"F2 設定", L"F2 Settings", L"F2 設定"),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, CW_USEDEFAULT, CW_USEDEFAULT,
        660, 1046, g_main, NULL, GetModuleHandleW(NULL), NULL);
    g_f2_nrows = 0;
    /* Grouped rows (P1): 畫面 display / 聲音 sound / 操作 controls.
       Combo row = label + dropdown (62px); ● marks a value changed
       from the global default, refreshed live. Creation order is the
       visual order, so Tab/Up/Down walk the groups top to bottom. */
    int y = 76;
    y = rx_f2_group(y, rx_tr(L"【畫面】", L"[Display]", L"【画面】"), 201);
    {
        const wchar_t *lbl_text = rx_tr(
            L"語言 Language（繁體中文 / English / 日本語，也可按 F3）",
            L"Language (繁體中文 / English / 日本語, or press F3)",
            L"言語 Language（繁體中文 / English / 日本語、F3でも可）");
        HWND lbl = rx_f2_label(28, y, 600, lbl_text);
        static const wchar_t *const lang_labels[] = {
            L"繁體中文", L"English", L"日本語"};
        int li = rx_ieq(g_set.language, "en") ? 1
                 : rx_ieq(g_set.language, "ja") ? 2 : 0;
        g_f2_lang = rx_f2_combo_labels(28, y + 28, 600, lang_labels, 3, li);
        rx_f2_register(lbl, g_f2_lang, lbl_text, 1, NULL, 0, 0);
        y += 62;
    }
    {
        const wchar_t *lbl_text = rx_tr(L"濾鏡 Filter（預設 crt）",
                                        L"Filter (default crt)",
                                        L"フィルター（既定 crt）");
        HWND lbl = rx_f2_label(28, y, 600, lbl_text);
        static const char *const filters[] = {"original", "bilinear",
                                              "pixelart", "crt"};
        g_f2_filter = rx_f2_combo(28, y + 28, 600, filters, 4,
                                  rx_filter_canonical(g_set.filter));
        rx_f2_register(lbl, g_f2_filter, lbl_text, 0, L"crt", 0, 0);
        y += 62;
    }
    /* CRT filter (SSF2T-style): scan/curve percent dropdowns
       (0..100 step 10, Left/Right cycle) + three toggles + bezel. */
    {
        static const char *const pcts[] = {"0", "10", "20", "30", "40", "50",
                                           "60", "70", "80", "90", "100"};
        struct { const wchar_t *label; int x; HWND *edit; int value;
                 const wchar_t *def; } crt_rows[] = {
            {rx_tr(L"CRT 掃描線 %（預設 60）", L"CRT scanline % (60)",
                   L"CRT走査線 %（60）"), 28, &g_f2_crt_scan,
             g_set.crt_scan, L"60"},
            {rx_tr(L"CRT 曲率 %（預設 30）", L"CRT curvature % (30)",
                   L"CRT曲率 %（30）"), 342, &g_f2_crt_curve,
             g_set.crt_curve, L"30"},
        };
        for (int i = 0; i < 2; i++) {
            HWND lbl = rx_f2_label(crt_rows[i].x, y, 290, crt_rows[i].label);
            char cur[16];
            snprintf(cur, sizeof cur, "%d", crt_rows[i].value);
            *crt_rows[i].edit = rx_f2_combo(crt_rows[i].x, y + 28, 290,
                                            pcts, 11, cur);
            rx_f2_register(lbl, *crt_rows[i].edit, crt_rows[i].label, 0,
                           crt_rows[i].def, 0, 0);
        }
        y += 62;
        struct { const wchar_t *label; int x, dy; HWND *box; int value;
                 int def; } crt_boxes[] = {
            {rx_tr(L"磷光罩（預設開）", L"Phosphor mask (on)", L"マスク（オン）"), 28, 0, &g_f2_crt_mask, g_set.crt_mask, 1},
            {rx_tr(L"輝光（預設開）", L"Glow (on)", L"グロー（オン）"), 342, 0, &g_f2_crt_glow, g_set.crt_glow, 1},
            {rx_tr(L"暗角（預設開）", L"Vignette (on)", L"ビネット（オン）"), 28, 34, &g_f2_crt_vignette, g_set.crt_vignette, 1},
            {rx_tr(L"全螢幕邊條（概念）", L"Fullscreen bezel (concept)",
                   L"全画面ベゼル（概念）"), 342, 34, &g_f2_bezel,
             g_set.bezel, 0},
        };
        for (int i = 0; i < 4; i++) {
            *crt_boxes[i].box = CreateWindowW(L"BUTTON", crt_boxes[i].label,
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                crt_boxes[i].x, y + crt_boxes[i].dy, 290, 32, g_f2, NULL,
                NULL, NULL);
            SendMessageW(*crt_boxes[i].box, BM_SETCHECK,
                         crt_boxes[i].value ? BST_CHECKED : BST_UNCHECKED, 0);
            rx_f2_subclass(*crt_boxes[i].box);
            rx_f2_register(*crt_boxes[i].box, *crt_boxes[i].box,
                           crt_boxes[i].label, 2, NULL, 0, crt_boxes[i].def);
        }
        y += 70;
    }
    y = rx_f2_group(y, rx_tr(L"【聲音】", L"[Sound]", L"【サウンド】"), 202);
    {
        const wchar_t *lbl_text = rx_tr(
            L"MIDI 模式（external=SC-8850 / mt32=內建 Munt / off）",
            L"MIDI mode (external=SC-8850 / mt32=built-in Munt / off)",
            L"MIDIモード（external=SC-8850 / mt32=内蔵Munt / off）");
        HWND lbl = rx_f2_label(28, y, 600, lbl_text);
        static const char *const modes[] = {"external", "mt32", "off", "internal"};
        g_f2_mode = rx_f2_combo(28, y + 28, 600, modes, 4, g_set.midi_mode);
        rx_f2_register(lbl, g_f2_mode, lbl_text, 0, L"external", 0, 0);
        y += 62;
    }
    {
        const wchar_t *lbl_text = rx_tr(
            L"MIDI 裝置（系統裝置，預設 USB MIDI）",
            L"MIDI device (system devices, default USB MIDI)",
            L"MIDIデバイス（システム、既定 USB MIDI）");
        HWND lbl = rx_f2_label(28, y, 600, lbl_text);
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
        g_f2_dev = rx_f2_combo(28, y + 28, 600, dev_ptrs, ndev,
                               g_set.midi_device);
        rx_f2_register(lbl, g_f2_dev, lbl_text, 0, L"USB MIDI", 0, 0);
        y += 62;
    }
    {
        const wchar_t *lbl_text = rx_tr(
            L"MIDI In 裝置（鍵盤輸入，預設 None=不開啟）",
            L"MIDI In device (keyboard input, default None = off)",
            L"MIDI Inデバイス（キーボード入力、既定 None＝オフ）");
        HWND lbl = rx_f2_label(28, y, 600, lbl_text);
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
        g_f2_indev = rx_f2_combo(28, y + 28, 600, indev_ptrs, nindev,
                                 g_set.midi_in_device[0]
                                     ? g_set.midi_in_device : "None");
        rx_f2_register(lbl, g_f2_indev, lbl_text, 0, L"None", 0, 0);
        y += 62;
    }
    y = rx_f2_group(y, rx_tr(L"【操作】", L"[Controls]", L"【操作】"), 203);
    {
        const wchar_t *lbl_text = rx_tr(L"機型", L"Model", L"機種");
        HWND lbl = rx_f2_label(28, y, 600, lbl_text);
        static const char *const machines[] = {"x68000", "super", "xvi"};
        g_f2_machine = rx_f2_combo(28, y + 28, 600, machines, 3,
                                   g_set.machine);
        rx_f2_register(lbl, g_f2_machine, lbl_text, 0, L"x68000", 0, 0);
        y += 62;
    }
    {
        const wchar_t *lbl_text = rx_tr(
            L"載入加速（惡魔城預設開機 Warp）",
            L"Load acceleration (Dracula defaults to boot warp)",
            L"ロード加速（悪魔城は起動ワープが既定）");
        HWND lbl = rx_f2_label(28, y, 600, lbl_text);
        const wchar_t *accel_labels[4];
        accel_labels[0] = rx_accel_label("off");
        accel_labels[1] = rx_accel_label("auto");
        accel_labels[2] = rx_accel_label("boot");
        accel_labels[3] = rx_accel_label("manual");
        int ai = rx_ieq(g_set.load_accel, "auto") ? 1
                 : rx_ieq(g_set.load_accel, "boot") ? 2
                 : rx_ieq(g_set.load_accel, "manual") ? 3 : 0;
        g_f2_accel = rx_f2_combo_labels(28, y + 28, 600, accel_labels, 4, ai);
        rx_f2_register(lbl, g_f2_accel, lbl_text, 1, NULL, 0, 0);
        y += 62;
    }
    {
        const wchar_t *lbl_text = rx_tr(
            L"HostDir 模式（固定目錄→HDD2 資料盤；路徑寫 Info 的 HostDir=）",
            L"HostDir mode (fixed folder to HDD2 data disk; path is Info HostDir=)",
            L"HostDirモード（固定フォルダ→HDD2。パスはInfoのHostDir=）");
        HWND lbl = rx_f2_label(28, y, 600, lbl_text);
        static const char *const hd_modes[] = {"readonly", "readwrite"};
        g_f2_hostdir = rx_f2_combo(28, y + 28, 600, hd_modes, 2,
            rx_ieq(g_set.host_dir_mode, "readwrite") ? "readwrite"
                                                     : "readonly");
        rx_f2_register(lbl, g_f2_hostdir, lbl_text, 0, L"readonly", 0, 0);
        y += 62;
    }
    {
        const wchar_t *lbl_text = rx_tr(
            L"虛擬日文鍵盤（開發中，預設關；全螢幕邊條，右Ctrl+K）",
            L"Virtual Japanese keyboard (in development, off; fullscreen bars, Right Ctrl+K)",
            L"仮想日本語キーボード（開発中、既定オフ。全画面ベゼル、右Ctrl+K）");
        g_f2_vkbd = CreateWindowW(L"BUTTON", lbl_text,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
            28, y, 600, 32, g_f2, NULL, NULL, NULL);
        SendMessageW(g_f2_vkbd, BM_SETCHECK,
                     g_set.virtual_keyboard ? BST_CHECKED : BST_UNCHECKED, 0);
        rx_f2_subclass(g_f2_vkbd);
        rx_f2_register(g_f2_vkbd, g_f2_vkbd, lbl_text, 2, NULL, 0, 0);
        y += 36;
    }
    {
        const wchar_t *lbl_text = rx_tr(
            L"掛載資訊第二視窗（FD/CD 退片更換；無 UI 直啟預設開）",
            L"Mount-info second window (FD/CD eject/change; direct launch defaults on)",
            L"マウント情報ウィンドウ（FD/CD交換。直接起動は既定オン）");
        g_f2_mount = CreateWindowW(L"BUTTON", lbl_text,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
            28, y, 600, 32, g_f2, NULL, NULL, NULL);
        SendMessageW(g_f2_mount, BM_SETCHECK,
                     g_set.mount_window ? BST_CHECKED : BST_UNCHECKED, 0);
        rx_f2_subclass(g_f2_mount);
        rx_f2_register(g_f2_mount, g_f2_mount, lbl_text, 2, NULL, 0, 0);
        y += 40;
    }
    rx_f2_mark_refresh();
    HWND note = CreateWindowW(L"STATIC",
        rx_tr(L"儲存至 RetroX68K.ini（使用者資料，更新包不覆蓋）。●＝已改離全域預設。語言文字立即生效，字體下次啟動套用。\n↑↓ 選列，←→ 循環選擇（也可點下拉），不用打字。Esc 取消，F2／Enter 儲存。",
              L"Saved to RetroX68K.ini (user data; updates never overwrite it). ● = changed from the global default. Language text applies now, the font at next launch.\nUp/Down rows, Left/Right cycle (or click the dropdown), no typing. Esc cancels, F2/Enter saves.",
              L"RetroX68K.iniに保存（ユーザーデータ、更新で上書きしません）。●＝全体の既定から変更済み。言語の文字は即時、フォントは次回起動時に適用。\n↑↓行選択、←→切替（ドロップダウンも可）、入力不要。Esc取消、F2/Enter保存。"),
        WS_CHILD | WS_VISIBLE, 28, y, 600, 66, g_f2, NULL, NULL, NULL);
    SendMessageW(note, WM_SETFONT, (WPARAM)g_font_f2, TRUE);
    HWND save = CreateWindowW(L"BUTTON",
                  rx_tr(L"儲存", L"Save", L"保存"),
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                  392, y + 72, 110, 40, g_f2, (HMENU)1, NULL, NULL);
    HWND cancel = CreateWindowW(L"BUTTON",
                  rx_tr(L"取消", L"Cancel", L"取消"),
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                  518, y + 72, 110, 40, g_f2, (HMENU)2, NULL, NULL);
    rx_f2_subclass(save);
    rx_f2_subclass(cancel);
    EnableWindow(g_main, FALSE);
    ShowWindow(g_f2, SW_SHOW);
    SetFocus(g_f2_lang);
}

static LRESULT CALLBACK rx_list_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_KEYDOWN) {
        switch (wp) {
        case VK_RETURN: rx_launch(); return 0;
        case VK_F1: rx_help(); return 0;
        case VK_F2: rx_settings_dialog(); return 0;
        case VK_F3: rx_cycle_language(); return 0;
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
        case 102: rx_help(); break;
        case 103: rx_settings_dialog(); break;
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
    case WM_KEYDOWN:
        if (wp == VK_F1) rx_help();
        else if (wp == VK_F2) rx_settings_dialog();
        else if (wp == VK_F3) rx_cycle_language();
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
int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show) {
    (void)prev;
    (void)cmdline;
    wchar_t exe[RX_PATH];
    GetModuleFileNameW(NULL, exe, RX_PATH);
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (slash) *slash = 0;
    rx_from_wide(exe, g_root, sizeof g_root);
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
                LocalFree(argv_w);
                return rx_mount_child_main(port_file, pid, title, dir,
                                           machine);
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
    g_main = CreateWindowW(L"RetroX68KMain", L"RetroX68K — neetan fork",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1280, 800,
        NULL, NULL, inst, NULL);
    g_list = CreateWindowExW(0, L"LISTBOX", L"",
        WS_CHILD | WS_VISIBLE | LBS_NOTIFY | LBS_OWNERDRAWFIXED |
        LBS_HASSTRINGS | WS_VSCROLL | WS_BORDER,
        24, 84, 480, 600, g_main, (HMENU)106, inst, NULL);
    SendMessageW(g_list, LB_SETITEMHEIGHT, 0, 58);
    g_list_orig = (WNDPROC)SetWindowLongPtrW(g_list, GWLP_WNDPROC,
                                             (LONG_PTR)rx_list_proc);
    g_cover = CreateWindowW(L"RetroX68KCover", L"",
        WS_CHILD | WS_VISIBLE, 528, 84, 700, 360, g_main, NULL, inst, NULL);
    g_detail = CreateWindowExW(0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL |
        WS_BORDER,
        528, 500, 700, 200, g_main, NULL, inst, NULL);
    SendMessageW(g_detail, WM_SETFONT, (WPARAM)g_font_detail, TRUE);
    SendMessageW(g_detail, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                 MAKELPARAM(12, 12));
    g_status = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                             24, 756, 640, 28, g_main, NULL, inst, NULL);
    SendMessageW(g_status, WM_SETFONT, (WPARAM)g_font_ui, TRUE);
    for (int i = 0; i < 5; i++) {
        HWND b = CreateWindowW(L"BUTTON", L"", 
                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                      700 + i * 112, 752, 104, 34, g_main,
                      (HMENU)(LONG_PTR)(101 + i), inst, NULL);
        SendMessageW(b, WM_SETFONT, (WPARAM)g_font_btn, TRUE);
        g_btns[i] = b;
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
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
#endif
