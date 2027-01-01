#!/usr/bin/env python3
"""Stamps ORBIT_VERSION/package.json and rebuilds payloads.json, icons.json & build/SHA256SUMS."""
import base64
import datetime
import hashlib
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
REPO = "fynnnnnnn/orbit-store-ps5-14xx"


def stamp(ver):
    oh = ROOT / "backend" / "orbit.h"
    txt = oh.read_text(encoding="utf-8")
    new_txt, n = re.subn(r'#define ORBIT_VERSION "[^"]+"', f'#define ORBIT_VERSION "{ver}"', txt, count=1)
    if n != 1:
        sys.exit("ERROR: ORBIT_VERSION define not found in backend/orbit.h")
    oh.write_text(new_txt, encoding="utf-8", newline="\n")

    pj = ROOT / "package.json"
    p_txt = pj.read_text(encoding="utf-8")
    new_p, n = re.subn(r'"version": "[^"]+"', f'"version": "{ver}"', p_txt, count=1)
    if n != 1:
        sys.exit("ERROR: version field not found in package.json")
    pj.write_text(new_p, encoding="utf-8", newline="\n")

    pl = ROOT / "package-lock.json"
    if pl.exists():
        lock = json.loads(pl.read_text(encoding="utf-8"))
        lock["version"] = ver
        if isinstance(lock.get("packages"), dict) and isinstance(lock["packages"].get(""), dict):
            lock["packages"][""]["version"] = ver
        pl.write_text(json.dumps(lock, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(f"[meta] stamped version {ver}")


def catalog(ver, tv_zip):
    tag = f"v{ver}"
    elf_sha = hashlib.sha256((ROOT / "orbit_store.elf").read_bytes()).hexdigest()
    tv_sha = hashlib.sha256(pathlib.Path(tv_zip).read_bytes()).hexdigest()
    svg = (ROOT / "icon.svg").read_bytes().replace(b"\r\n", b"\n")
    icon_key = hashlib.sha256(svg).hexdigest()
    icon_val = "data:image/svg+xml;base64," + base64.b64encode(svg).decode()

    (ROOT / "icons.json").write_text(
        json.dumps({"icons": {icon_key: icon_val}}, indent=2) + "\n",
        encoding="utf-8",
        newline="\n",
    )
    payloads = {
        "name": "Orbit Store (14.00+)",
        "icons_url": "icons.json",
        "payloads": [{
            "id": "orbit-store",
            "name": "Orbit Store (14.00+)",
            "filename": "orbit_store.elf",
            "url": f"https://github.com/{REPO}/releases/download/{tag}/orbit_store.elf",
            "source": f"https://github.com/{REPO}",
            "description": (
                "Community PS5 14.00+ rebuild of Orbit Store with 14.xx Media-tab tile fallback "
                "and S0niSucks catalogue r131 feed. Open http://<PS5-IP>:34177 on your phone, PC "
                "or PS5. No kstuff needed to browse/download; playing downloaded games or using "
                "the TV app requires kstuff + ShadowMountPlus or Kraken Mount. Tested on FW 14.40."
            ),
            "last_update": datetime.date.today().isoformat(),
            "version": tag,
            "category": "Utilities & Tools",
            "checksum": elf_sha,
            "author": "fynnnnnnn",
            "details_url": f"https://raw.githubusercontent.com/{REPO}/main/README.md",
            "icon_key": icon_key,
            "receiveProtocol": 1,
        }],
    }
    (ROOT / "payloads.json").write_text(
        json.dumps(payloads, indent=2) + "\n",
        encoding="utf-8",
        newline="\n",
    )
    (ROOT / "build").mkdir(exist_ok=True)
    (ROOT / "build" / "SHA256SUMS").write_text(
        f"{elf_sha}  orbit_store.elf\n{tv_sha}  PPSA99177_1440.zip\n",
        encoding="utf-8",
        newline="\n",
    )
    print(f"[meta] updated payloads.json ({tag}), icons.json & build/SHA256SUMS")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "stamp":
        stamp(sys.argv[2])
    elif len(sys.argv) == 4 and sys.argv[1] == "catalog":
        catalog(sys.argv[2], sys.argv[3])
    else:
        sys.exit("Usage: release_meta.py stamp <ver> | catalog <ver> <tv_zip>")
