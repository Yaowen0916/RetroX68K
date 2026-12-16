# RetroX68K EMU

RetroX68K EMU is an emulator (neetan fork with a launcher UI), not a recomp.
RetroDOS recomp is the recompilation project; this one is clearly marked EMU.

X68000 preservation launcher for Windows: one menu, per-game disk/HDF
mounting, external MIDI output (e.g. SC-8850), an MT-32 option, and
no-UI direct launch (`RetroX68K.exe <CODE>`). Traditional Chinese
README: [README_zh-TW.md](README_zh-TW.md).

## Thanks first — this is a fork

The engine is a **fork of [neetandev/neetan](https://github.com/neetandev/neetan)**
(BSD-3-Clause) — thank you, neetandev. MT-32 emulation uses munt_oxide
(LGPL-2.1); see `engine-src/licenses/`. This project combines programs
and knowledge collected from the internet and GitHub; it is not one
person's work. Maintenance capacity is limited; users are encouraged
to help one another.

## Bring your own files

No BIOS, MT-32 ROMs, game disks, or cover art are included, and no
binaries are distributed here — source only. Bring your own legally
obtained files: IPL/CGROM in `engines/roms/x68k/`, MT-32 ROMs in
`engines/roms/mt32/`, games in `GAME/<CODE>/`, optional title/cover in
`Info/<CODE>.ini` / `Info/<CODE>.jpg`.

## Current features

- Menu: arrows + Enter, F1 help, F2 settings, F3 language
  (Traditional Chinese / English / Japanese), F5 rescan, Esc quit.
  In game, F11 is the guest XF1 key; Alt+Enter toggles fullscreen,
  and the picture fills the window.
- Disk swapping: a small mount window (right side bar in fullscreen)
  with Next disk / Eject per drive and a minimize button; it pops up
  automatically when a disk change is needed. Limitation: prompts
  that only show text and wait for a key cannot be detected — click
  the taskbar icon to bring the window back. See
  [MOUNT_WINDOW_zh-TW.md](MOUNT_WINDOW_zh-TW.md).
- Boot warp (load acceleration) on by default, adjustable in F2.
- MIDI output device and filter/CRT settings in F2; per-game
  overrides in `Info/<CODE>.ini`. Dracula X sound choice: 3 = external
  MIDI (SC-8850), 2 = MT-32.

## Engine source

`engine-src/` contains every file modified or added relative to
upstream neetan (external MIDI in/out, mounting IPC and mount window,
analog mouse, CAPCOM6, MT-32 wiring, boot warp), at its upstream
relative path, so the fork delta is exact and reviewable. The full
upstream tree is not duplicated here; clone neetan and overlay
`engine-src/` to rebuild. See `build-engine.bat`. The launcher builds
with `build.bat` (Windows) or `./build.sh`.

Updates replace only `RetroX68K.exe` and `engines/neetan.exe`;
`GAME/`, `Info/`, `RetroX68K.ini`, `saves/` and `engines/roms/` are
user data and are never overwritten.
