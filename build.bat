@echo off
rem Build RetroX68K.exe on Windows (requires zig on PATH).
zig cc -target x86_64-windows-gnu -O2 -Wl,--subsystem,windows -o RetroX68K.exe src\RetroX68K.c -luser32 -lgdi32 -lkernel32 -lgdiplus -lwinmm -lws2_32 -lcomdlg32 -lshell32 -lole32
