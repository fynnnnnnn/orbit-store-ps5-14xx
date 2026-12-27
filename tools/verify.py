#!/usr/bin/env python3
"""Verify orbit_store.elf has PS5 14.xx SDK support, expected imports, own update feeds, and S0niSucks catalogue."""
import hashlib
import os
import pathlib
import re
import subprocess
import sys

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

print(f"File:      {elf.name} ({len(raw):,} bytes, {'OK' if under_limit else 'OVER 64 MiB!'})")
print(f"Version:   {expected_ver} (store={'OK' if ver_in_store else 'STALE!'} runtime={'OK' if ver_in_runtime else 'STALE!'})")
print(f"SHA-256:   {hashlib.sha256(raw).hexdigest()}")
print(f"NEEDED:    {needed}")
print(f"FW table:  14.22={c1422}  14.40={c1440}  14.42={c1442}")
print(f"Catalogue: {'S0niSucks' if has_cat else 'MISSING'}")
print(f"Own feeds: updates={'OK' if has_upd else 'MISSING'} announcements={'OK' if has_ann else 'MISSING'} no-saawant12={'OK' if no_old_feeds else 'LEAK!'}")
print(f"14.xx tile fallback: {'OK' if has_fallback else 'MISSING'}")

if not (
    c1440 >= 2 and has_cat and has_upd and has_ann and no_old_feeds and has_fallback and under_limit
    and ver_in_store and ver_in_runtime
    and needed[:2] == ["libSceIpmi.sprx", "libSceAppInstUtil.sprx"]
):
    sys.exit("FAILED verification checks")
print("ALL CHECKS PASSED")
