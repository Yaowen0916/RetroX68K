# RetroX68K

X68000 preservation launcher for Windows: one menu, per-game disk/HDF
mounting, external MIDI output (e.g. SC-8850), MT-32 option, and
no-UI direct launch (`RetroX68K.exe <CODE>`).

## Thanks first

The engine is a **fork of neetan** (BSD-3-Clause) — thank you, neetan.
MT-32 emulation uses munt_oxide (LGPL-2.1). This project is a
combination of programs collected from the internet and GitHub; it is
not one person's work. Maintenance capacity is limited; users are
encouraged to help one another.

No BIOS, MT-32 ROMs, game disks, or cover art are included. Bring
your own legally obtained files (IPL/CGROM in `engines/roms/x68k/`,
games in `GAME/<CODE>/`) and update the tool yourself.

## Engine source

`engine-src/` in this upload contains every file modified or added
relative to upstream neetan (MIDI in/out, mounting IPC, virtual
keyboard, analog mouse, CAPCOM6, MT-32 wiring), at its upstream
relative path, so the fork delta is exact and reviewable. The full
upstream tree (2,146 files, ~80 MB including binary assets) exceeds
the snapshot upload limit and is not duplicated here; clone neetan
and overlay `engine-src/` to rebuild. See `build-engine.bat`.

Menu: F1 help, F2 settings, F3 language (Traditional Chinese /
English / Japanese), F5 rescan. In game F11 is guest XF1.
