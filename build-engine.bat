@echo off
rem RetroX68K engine build (Windows): neetan fork, gui+x68k+mt32 (Munt, LGPL-2.1; sc55 OFF)
rem MT-32 ROMs are user-supplied in engines\roms\mt32\ and never packaged.
rem Requires: Rust stable (rustup) + MSVC Build Tools. Output: engines\neetan.exe
setlocal
cd /d %~dp0engine-src
cargo build --release --no-default-features --features gui,x68k,mt32,sdl3-build-from-source || exit /b 1
if not exist ..\engines mkdir ..\engines
copy /y target\release\neetan.exe ..\engines\neetan.exe
for /r target\release\build %%f in (SDL3.dll) do copy /y "%%f" ..\engines\SDL3.dll
echo Done: engines\neetan.exe
echo Test: engines\neetan.exe --settings engines\neetan.conf --machine X68000 --midi external --midi-device "SC-8850" --fdd1 GAME\DRACULA_X68K\Disk1.dim --fdd2 GAME\DRACULA_X68K\Disk2.dim
