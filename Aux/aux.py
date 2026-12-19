#!/usr/bin/env python3
# RetroX68K EMU 輔助：拖入舊目錄/zip/檔案，遞迴掃子目錄重整到新位置。
# 只複製不刪舊檔；重複去重；衝突不覆寫並寫 log。
import hashlib, os, re, shutil, sys, tempfile, zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DISK_EXT = {".dim", ".xdf", ".hdm", ".d88", ".hdf", ".dsk"}
BIOS = {"cgrom.dat", "rh-ix0897cezz.ic12", "rh-ix0898cezz.ic11"}
MT32 = {"mt32_control.rom", "mt32_pcm.rom", "cm32l_control.rom", "cm32l_pcm.rom"}
ALIASES = {"dracula": "DRACULA_X68K", "garou": "GAROU_SP_X68K",
           "sf2ce": "SF2CE_X68K", "aburner2": "ABURNER2_X68K",
           "bubble": "BUBBLE_BOBBLE_X68K"}
log_lines = []

def log(msg):
    print(msg); log_lines.append(msg)

def sha(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for c in iter(lambda: f.read(1 << 20), b""):
            h.update(c)
    return h.hexdigest()

def code_for(path, rel_parts):
    parts = [p.lower() for p in rel_parts]
    # Last "game" segment wins: a zip named game.zip puts its stem first,
    # and GAME\<代號>\ inside it is the real code.
    for i in range(len(parts) - 1, -1, -1):
        if parts[i] == "game" and i + 1 < len(rel_parts) - 1:
            return re.sub(r"[^A-Za-z0-9_.-]", "_", rel_parts[i + 1]).upper()
    stem = path.stem.lower()
    for k, v in ALIASES.items():
        if k in stem or any(k in p for p in parts):
            return v
    return re.sub(r"[^A-Za-z0-9_.-]", "_", path.stem).upper() or "GAME"

def dest_for(path, rel_parts):
    name, low, ext = path.name, path.name.lower(), path.suffix.lower()
    parts = [p.lower() for p in rel_parts]
    if low in BIOS or (low.startswith("ipl") and ext in {".rom", ".dat", ".bin"}):
        return ROOT / "engines/roms/x68k" / name
    if low in MT32:
        return ROOT / "engines/roms/mt32" / name
    if "info" in parts and ext in {".ini", ".jpg", ".png"}:
        return ROOT / "Info" / name
    if "saves" in parts:
        i = parts.index("saves")
        return ROOT / "saves" / Path(*rel_parts[i + 1:])
    if ext in DISK_EXT:
        return ROOT / "GAME" / code_for(path, rel_parts) / name
    if low == "retro x68k.ini".replace(" ", ""):
        return None  # 設定不覆蓋
    return None

def place(src, rel_parts):
    dst = dest_for(src, rel_parts)
    if dst is None:
        return
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists():
        if sha(dst) == sha(src):
            log(f"重複略過 {dst.relative_to(ROOT)}")
        else:
            log(f"衝突不覆寫 {dst.relative_to(ROOT)}（來源 {src}）")
        return
    shutil.copy2(src, dst)
    log(f"已複製 {dst.relative_to(ROOT)}")

def scan(base, rel_prefix=()):
    base = Path(base)
    if base.is_file():
        if base.suffix.lower() == ".zip":
            with tempfile.TemporaryDirectory() as td:
                try:
                    with zipfile.ZipFile(base) as z:
                        z.extractall(td)
                except Exception as e:
                    log(f"zip 打不開 {base}: {e}"); return
                scan(Path(td), rel_prefix + (base.stem,))
        else:
            place(base, rel_prefix + (base.name,))
        return
    for p in sorted(base.rglob("*")):
        if p.is_file():
            rel = rel_prefix + p.relative_to(base).parts
            if p.suffix.lower() == ".zip":
                scan(p, rel[:-1])
            else:
                place(p, rel)

def main(argv):
    if not argv:
        print("把舊 RetroX68K 目錄、zip 或磁碟檔拖進 RetroX68K 主視窗即可匯入（或拖到「輔助-拖入舊目錄.bat」上）。")
        return 0
    for a in argv:
        scan(Path(a))
    (ROOT / "Aux" / "aux-log.txt").write_text("\n".join(log_lines) + "\n", encoding="utf-8")
    print("完成。舊檔未刪，紀錄在 Aux\\aux-log.txt")
    return 0

if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
