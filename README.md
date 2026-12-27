# Orbit Store for PS5 — Firmware 14.40 Edition

Community fork & rebuild of [saawant12/orbit-store-ps5](https://github.com/saawant12/orbit-store-ps5) (**v1.9.7**)
updated for **PS5 firmware 14.40** (and 14.23 / 14.42) with the maintained
[S0niSucks/orbit-store-ps5](https://github.com/S0niSucks/orbit-store-ps5) catalogue feed (**r131** bundled, automatic
updates for newer revisions).

Unofficial community build. Not a product of Sony, and not affiliated with the original Orbit Store author.

## What changed vs. upstream v1.9.7

- **PS5 14.40 SDK:** Rebuilt against [ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk) `master` (`dfcd88c`)
  instead of SDK v0.43, adding kernel offsets for firmware **14.23, 14.40 and 14.42**.
- **Media-tab tile on 14.40 (`launcher/platform_ps5.c`):** Firmware 14.40 removed `sceAppInstUtilAppInstallTitleDir`
  (`Wudg3Xe3heE`). The launcher now falls back dynamically to `sceAppInstUtilAppInstallAll(NULL)` without adding a
  mandatory import.
- **Updated catalogue (`backend/catalog.c`):** Bundles `catalogue-r131` (3,125 games, 6,765 releases, 670 add-ons) and
  points live refreshes (**App settings → Game catalogue → Refresh catalogue**) to
  `https://raw.githubusercontent.com/S0niSucks/orbit-store-ps5/main/catalogue-v8.enc`.

## Releases & Downloads

Every release on the [Releases page](https://github.com/fynnnnnnn/orbit-store-ps5-1440/releases) ships:

- **`orbit_store.elf`** — standalone PS5 background service & web UI (**no kstuff needed**).
- **`PPSA99177_1440.zip`** — native TV app folder with the 14.40 `orbit_store.elf` bundled inside
  `PPSA99177/orbit/orbit_store.elf`.
- **`SHA256SUMS`** — SHA-256 checksums for all release files.

## Requirements

| Mode | What you need on the PS5 |
|---|---|
| **Browser / Media-tab (`orbit_store.elf`)** | Jailbroken PS5 with an ELF loader (port `9021`) or [Payload Manager](https://github.com/itsPLK/ps5-payload-manager). **No kstuff needed.** |
| **Native TV app (`PPSA99177_1440.zip`)** | 14.40-compatible `kstuff` ([ReSo72/kstuff-1440](https://github.com/ReSo72/kstuff-1440)) + `ShadowMountPlus` ([Fenix46/ShadowMountPlus-14.23](https://github.com/Fenix46/ShadowMountPlus-14.23)) or [Kraken Mount](https://github.com/quer3q/kraken-mount). |

### Firmware support

| Firmware | Status | Notes |
|---|---|---|
| **14.40** | ✅ Tested | Launch, Media-tab tile registration, UI, downloads and installation verified on a retail PS5 14.40 |
| 14.42, 14.23, 14.22, 14.20, 14.10, 14.00 | 🟡 Untested, likely to work | Covered by the same SDK kernel table |
| 1.00 to 13.60 | 🟠 Untested | Supported by the SDK; `Wudg3Xe3heE` is tried before `sceAppInstUtilAppInstallAll` |

## Start

### Option 1 — Payload Manager *(once repository is public)*

1. Open **Payload Manager → Settings → Manage Sources → Add Source**.
2. Add:
   ```text
   https://raw.githubusercontent.com/fynnnnnnn/orbit-store-ps5-1440/main/payloads.json
   ```
3. Install and launch **Orbit Store (14.40)**.

### Option 2 — Send directly to ELF loader (port 9021)

```powershell
powershell -ExecutionPolicy Bypass -File tools\send.ps1 <PS5-IP>
```

Then open Orbit Store via:
- the **Orbit Store** tile in the PS5 **Media** tab, or
- `http://<PS5-IP>:34177` on your phone, PC or PS5 browser.

### Option 3 — Native TV app (Games row)

1. Load `kstuff` (14.40) and `ShadowMountPlus` (14.40) or `Kraken Mount`.
2. Extract `PPSA99177_1440.zip` and copy the `PPSA99177/` folder to `/data/homebrew/PPSA99177/`.
3. Launch **Orbit Store** from the PS5 Games row.

## Build from source (Windows, without WSL or Docker)

The build uses portable tools in `..\HomeBrew\_toolchain` (or set `ORBIT_TOOLCHAIN`):

- `msys64` — Clang / LLD / LLVM tools
- `sdk1440` — [ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk) with 14.40/14.42 `crt1.o` and `prospero-lld.exe`
- `orbit/pacbrew` — [PacBrew](https://github.com/ps5-payload-dev/pacbrew-repo) v0.41.1 headers & static libs (`libcurl`, `libmicrohttpd`, `libarchive`, `openssl`, `lzma`, `bz2`, `zlib`, `zstd`, `psl`, `iconv`)
- `orbit/deps` — `7z2603-src.7z`, `unrarsrc-7.2.7.tar.gz`, `sqlite-amalgamation-3540100.zip`, `cjson/`, `cacert.pem`, `catalogue-v8.enc`

```powershell
npm.cmd ci                        # once: installs React/Vite web UI dependencies
python tools\build.py --ui        # builds web UI, embeds catalogue & compiles orbit_store.elf
python tools\verify.py            # checks 14.40 offsets, DT_NEEDED and SHA-256
```

Pass `--pack-tv` to also repackage `PPSA99177_1440.zip` with the new `orbit_store.elf`.

## Safety

- Every release asset comes with a SHA-256 checksum in `SHA256SUMS` and `payloads.json`.
- Full source code for the PS5 payload and web UI is in this repository.
- Payloads run with full privileges on your console. Save your game before testing.

## Credits and licence

GPL-3.0-or-later, see [LICENSE](LICENSE) and [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

- Upstream application: [saawant12/orbit-store-ps5](https://github.com/saawant12/orbit-store-ps5) v1.9.7 (GPL-3.0-or-later)
- Community catalogue feed: [S0niSucks/orbit-store-ps5](https://github.com/S0niSucks/orbit-store-ps5) (`catalogue-r131`)
- Toolchain & libraries: [ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk),
  [PacBrew](https://github.com/ps5-payload-dev/pacbrew-repo), 7-Zip, UnRAR, SQLite, cJSON, libcurl, OpenSSL,
  libmicrohttpd, libarchive, zlib, bzip2, xz
