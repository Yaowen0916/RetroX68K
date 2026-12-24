#!/usr/bin/env python3
"""RecompBOX/RetroDOS split checker: routes, counts, no flattening, no assets."""
import json, pathlib, sys
base = pathlib.Path(__file__).resolve().parent.parent
recomp = json.loads((base/"RecompBOX/gamedb-recompbox.json").read_text())
retro = json.loads((base/"RetroDOS/gamedb-retrodos.json").read_text())
errs = []
if len(recomp["games"]) != 15: errs.append(f"recomp count {len(recomp['games'])} != 15")
if any(g["route"] != "recomp" for g in recomp["games"]): errs.append("non-recomp in RecompBOX")
if retro["x68k_emu"]["route"] != "emu" or retro["x68k_emu"]["cheat"]: errs.append("x68k emu route/cheat wrong")
for p in base.rglob("*"):
    if p.suffix.lower() in {".exe",".dll",".zip",".rom",".bin",".hdf",".dim"}:
        errs.append(f"asset/binary in staging: {p}")
for name in ("RetroDOS/README.md","RecompBOX/README.md"):
    t = (base/name).read_text()
    if "誠實" in t: errs.append(f"{name} attitude word")
    if "github.com" not in t: errs.append(f"{name} credits missing")
    if len(t.splitlines()) > 45: errs.append(f"{name} over one screen: {len(t.splitlines())} lines")
print("FAIL", errs) if errs else print(f"PASS recomp=15 dos_names={len(retro['dos_simulation_names'])} emu=neetan")
sys.exit(1 if errs else 0)
