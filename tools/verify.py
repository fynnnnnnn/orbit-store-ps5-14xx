#!/usr/bin/env python3
"""Verify orbit_store.elf has PS5 14.40 SDK support, expected imports, and S0niSucks catalogue feed."""
import hashlib
import os
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
_tc_env = os.environ.get("ORBIT_TOOLCHAIN")
if _tc_env:
    TOOLCHAIN = pathlib.Path(_tc_env)
elif (ROOT.parent / "HomeBrew" / "_toolchain").exists():
    TOOLCHAIN = ROOT.parent / "HomeBrew" / "_toolchain"
else:
    TOOLCHAIN = ROOT.parent / "_toolchain"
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
has_feed = b"S0niSucks/orbit-store-ps5/main/catalogue-v8.enc" in raw
has_fallback = b"sceAppInstUtilAppInstallAll" in raw
under_limit = len(raw) <= 64 * 1024 * 1024

print(f"File:     {elf.name} ({len(raw):,} bytes, {'OK' if under_limit else 'OVER 64 MiB!'})")
print(f"SHA-256:  {hashlib.sha256(raw).hexdigest()}")
print(f"NEEDED:   {needed}")
print(f"FW table: 14.22={c1422}  14.40={c1440}  14.42={c1442}")
print(f"Feed:     {'S0niSucks' if has_feed else 'MISSING'}")
print(f"14.40 tile fallback: {'OK' if has_fallback else 'MISSING'}")

if not (c1440 >= 2 and has_feed and has_fallback and under_limit and needed[:2] == ["libSceIpmi.sprx", "libSceAppInstUtil.sprx"]):
    sys.exit("FAILED verification checks")
print("ALL CHECKS PASSED")
