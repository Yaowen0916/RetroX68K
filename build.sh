#!/bin/sh
# Cross-compile RetroX68K.exe (Windows x86_64) with zig; no assets involved.
set -eu
cd "$(dirname "$0")"
ZIG="${ZIG:-$HOME/workspace/zig-x86_64-linux-0.14.1/zig}"
"$ZIG" cc -target x86_64-windows-gnu -O2 -Wl,--subsystem,windows \
    -o RetroX68K.exe src/RetroX68K.c -luser32 -lgdi32 -lkernel32 -lgdiplus -lwinmm -lws2_32 -lcomdlg32 -lshell32 -lole32
echo "built RetroX68K.exe"

# zig emits a .pdb next to the exe; packaging keeps only the exe
rm -f RetroX68K.pdb
