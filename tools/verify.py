#!/usr/bin/env python3
"""Verify orbit_store.elf has PS5 14.xx SDK support, expected imports, own update feeds, and S0niSucks catalogue."""
import argparse
import hashlib
import os
import pathlib
import re
import subprocess
import sys
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
_tc_env = os.environ.get("ORBIT_TOOLCHAIN")
if _tc_env:
    TOOLCHAIN = pathlib.Path(_tc_env)
else:
    TOOLCHAIN = next(
        (p for p in (
            ROOT.parent / "HomeBrew" / "_toolchain",
            ROOT.parent.parent / "HomeBrew" / "_toolchain",
            ROOT.parent / "_toolchain",
        ) if p.exists()),
        ROOT.parent.parent / "HomeBrew" / "_toolchain",
    )
BIN = TOOLCHAIN / "msys64" / "clang64" / "bin"
READELF = str(BIN / "llvm-readelf.exe")
OBJDUMP = str(BIN / "llvm-objdump.exe")

ap = argparse.ArgumentParser(description="Verify orbit_store.elf and optional TV app ZIP.")
ap.add_argument("--tv-zip", help="Path to PPSA99177_1440.zip to verify byte-identical embedded ELF")
args = ap.parse_args()

elf = ROOT / "orbit_store.elf"
if not elf.exists():
    sys.exit("ERROR: orbit_store.elf not found. Run: python tools/build.py")

raw = elf.read_bytes()
dyn = subprocess.check_output([READELF, "-d", str(elf)], text=True)
needed = [line.split("[")[-1].rstrip("]") for line in dyn.splitlines() if "(NEEDED)" in line]
dis = subprocess.check_output([OBJDUMP, "-d", str(elf)], text=True, errors="ignore")

c1422, c1440, c1442 = dis.count("0x14220000"), dis.count("0x14400000"), dis.count("0x14420000")
has_cat = b"S0niSucks/orbit-store-ps5/main/catalogue-v8.enc" in raw
has_upd = b"fynnnnnnn/orbit-store-ps5-14xx/main/payloads.json" in raw
has_ann = b"fynnnnnnn/orbit-store-ps5-14xx/main/announcements.json" in raw
no_old_feeds = b"raw.githubusercontent.com/saawant12/orbit-store-ps5/" not in raw
has_fallback = b"sceAppInstUtilAppInstallAll" in raw
under_limit = len(raw) <= 64 * 1024 * 1024
ver_match = re.search(r'#define\s+ORBIT_VERSION\s+"([^"]+)"', (ROOT / "backend" / "orbit.h").read_text())
expected_ver = ver_match.group(1) if ver_match else ""
ua_marker = f"Orbit-Store/{expected_ver}".encode("utf-8")
runtime_elf = ROOT / "build" / "orbit_runtime.elf"
ver_in_store = bool(expected_ver) and ua_marker in raw
ver_in_runtime = (not runtime_elf.exists()) or (bool(expected_ver) and ua_marker in runtime_elf.read_bytes())

tv_zip = pathlib.Path(args.tv_zip) if args.tv_zip else (TOOLCHAIN / "orbit" / "PPSA99177_1440.zip")
tv_required = bool(args.tv_zip)
tv_ok = True
tv_summary = "skipped (not present)"
if tv_zip.exists():
    with zipfile.ZipFile(tv_zip, "r") as zf:
        names = set(zf.namelist())
        if "PPSA99177/orbit/orbit_store.elf" not in names or "PPSA99177/orbit/version.txt" not in names:
            tv_ok = False
            tv_summary = "MISSING embedded orbit_store.elf or version.txt!"
        else:
            tv_elf = zf.read("PPSA99177/orbit/orbit_store.elf")
            tv_ver = zf.read("PPSA99177/orbit/version.txt").decode("utf-8", "replace").strip()
            elf_match = tv_elf == raw
            ver_match_tv = bool(expected_ver) and tv_ver == expected_ver
            tv_ok = elf_match and ver_match_tv
            if tv_ok:
                tv_summary = f"OK (ELF byte-identical, version={tv_ver})"
            else:
                tv_summary = f"MISMATCH! (elf_match={elf_match}, version={tv_ver!r} != {expected_ver!r})"
elif tv_required:
    tv_ok = False
    tv_summary = f"NOT FOUND ({tv_zip})"

print(f"File:      {elf.name} ({len(raw):,} bytes, {'OK' if under_limit else 'OVER 64 MiB!'})")
print(f"Version:   {expected_ver} (store={'OK' if ver_in_store else 'STALE!'} runtime={'OK' if ver_in_runtime else 'STALE!'})")
print(f"SHA-256:   {hashlib.sha256(raw).hexdigest()}")
print(f"NEEDED:    {needed}")
print(f"FW table:  14.22={c1422}  14.40={c1440}  14.42={c1442}")
print(f"Catalogue: {'S0niSucks' if has_cat else 'MISSING'}")
print(f"Own feeds: updates={'OK' if has_upd else 'MISSING'} announcements={'OK' if has_ann else 'MISSING'} no-saawant12={'OK' if no_old_feeds else 'LEAK!'}")
print(f"14.xx tile fallback: {'OK' if has_fallback else 'MISSING'}")
print(f"TV app ZIP: {tv_summary}")

if not (
    c1440 >= 2 and has_cat and has_upd and has_ann and no_old_feeds and has_fallback and under_limit
    and ver_in_store and ver_in_runtime and tv_ok
    and needed[:2] == ["libSceIpmi.sprx", "libSceAppInstUtil.sprx"]
):
    sys.exit("FAILED verification checks")
print("ALL CHECKS PASSED")
