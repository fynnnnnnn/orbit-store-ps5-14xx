# Orbit Store for PS5 — Firmware 14.00+ Edition

Community fork & rebuild of [saawant12/orbit-store-ps5](https://github.com/saawant12/orbit-store-ps5) (based on
upstream v1.9.7, published here starting at **v1.0.0**) updated for **PS5 firmware 14.00+** (`14.00` – `14.42`) with
the maintained [S0niSucks/orbit-store-ps5](https://github.com/S0niSucks/orbit-store-ps5) catalogue feed (**r131**
bundled, automatic updates for newer revisions).

> **On firmware below 14.00?** You can simply use the original
> [saawant12/orbit-store-ps5](https://github.com/saawant12/orbit-store-ps5) release. This fork exists specifically for
> consoles on **14.00+** where the upstream v1.9.7 build (compiled against SDK v0.43) does not start.

Unofficial community build. Not a product of Sony, and not affiliated with the original Orbit Store author.

## What changed vs. upstream v1.9.7

- **PS5 14.xx SDK support:** Rebuilt against [ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk) `master`
  (`dfcd88c`) instead of SDK v0.43, adding kernel offsets for the **14.00 – 14.42** firmware family (`14.00`, `14.10`,
  `14.20`, `14.22`, `14.23`, `14.40`, `14.42`).
- **Media-tab tile fallback (`launcher/platform_ps5.c`):** Newer 14.xx firmwares removed
  `sceAppInstUtilAppInstallTitleDir` (`Wudg3Xe3heE`). The launcher still tries it first and dynamically falls back to
  `sceAppInstUtilAppInstallAll(NULL)` when unavailable, without adding a mandatory import.
- **Updated catalogue (`backend/catalog.c`):** Bundles `catalogue-r131` (3,125 games, 6,765 releases, 670 add-ons) and
  points live refreshes (**App settings → Game catalogue → Refresh catalogue**) to
  `https://raw.githubusercontent.com/S0niSucks/orbit-store-ps5/main/catalogue-v8.enc`.
- **Own update & announcement feeds (`backend/updates.c`, `backend/announcements.c`, `backend/tvapp.c`):**
  Pointed update and announcement feeds to `fynnnnnnn/orbit-store-ps5-14xx` with own `1.x.y` versioning (`ORBIT_VERSION`)
  so the in-app updater can never overwrite the console with an incompatible upstream SDK v0.43 build, and any stale
  upstream sunset notice is cleared automatically. The upstream in-app TV-app `.ffpkg` updater is cleanly disabled for
  the 14.00+ build (install/update the TV app via `PPSA99177_1440.zip` from GitHub Releases).
- **Homebrew tab (`backend/homebrew.c`, `src/Homebrew.tsx`, `backend/api.c`):** Dedicated **Homebrew** tab across all
  web UI layouts (Store, Crossbar, Cinema, Panorama) powered by the live [prosperostore.net](https://prosperostore.net)
  API (`darkxex/ps5-homebrew-catalog`) with local disk caching, category/type filters, search, strict 64-char SHA-256
  and UTF-8 boundary validation, pairing + refresh cooldown on detail fetches, full cache invalidation on refresh, and
  GitHub release downloads checked against the catalogue's SHA-256 checksum with automatic extraction to `homebrew/`.
- **Persistence, integrity & USB/exFAT safety (`backend/state_file.c`, `backend/state.c`, `backend/fs_sync.h`,
  `backend/transfer.c`, `backend/extract.c`, `backend/receive.c`, `backend/files.c`):** Unified 8 MiB limit on
  `state.json` save/load, atomic `state.json.bak` mirroring with automatic backup recovery (preserving unreadable files
  as `state.corrupt-*.json`), full SHA-256 re-verification before extraction retries (`archive_ready`), and a shared
  `orbit_sync_fd()` helper that retries `EINTR`, tolerates unsupported directory `fsync()` on external exFAT USB drives,
  and preserves already-published files with a `Sync unconfirmed` warning on genuine post-publish I/O errors.
- **Performance, artwork & handoff upgrades (`backend/catalog.c`, `backend/art.c`, `backend/main.c`,
  `backend/transfer.c`, `backend/transfer_writer.c`):** Raised catalogue limits to **16,384 releases / 32 MiB** with
  dynamic release storage, replaced `O(N²)` catalogue validation/counting loops with hash tables + `O(1)` cached status
  counts, reused persistent TLS `CURL` handles across **4** artwork workers (fixing failed-slot reuse and blocking
  private LAN IPs on redirects), added **auto-handoff on relaunch** over loopback HTTP (pausing active downloads with
  auto-resume before taking over), and increased download throughput buffers (**32 MiB** writer buffer / **1 MiB**
  writes, **256 KiB** libcurl receive buffer, **8 s** checkpoints with throttled `state.json.bak` mirroring, and reused
  USB `CURL` handles with 32 MiB windows).
- **Cleanup & CI:** Removed the upstream funding/donation fetcher & UI (`backend/support.c`) and legacy v0.6 notice;
  added host C regression tests (`tools/test.py` under ASan + UBSan, plus ThreadSanitizer on Linux GitHub Actions CI).

## Releases & Downloads

Every release on the [Releases page](https://github.com/fynnnnnnn/orbit-store-ps5-14xx/releases) ships:

- **`orbit_store.elf`** — standalone PS5 background service & web UI (no `kstuff` needed to browse and download; see
  [Requirements](#requirements) for playing games).
- **`PPSA99177_1440.zip`** — native TV app folder with the updated `orbit_store.elf` bundled inside
  `PPSA99177/orbit/orbit_store.elf`.
- **`SHA256SUMS`** — SHA-256 checksums for all release files.

## Requirements

| What you want to do | What you need on the PS5 |
|---|---|
| **Browse & download (`orbit_store.elf`)** | Jailbroken PS5 (14.00+) with an ELF loader (port `9021`) or [Payload Manager](https://github.com/itsPLK/ps5-payload-manager). **No `kstuff` needed** just to open the web UI, browse, download and extract files. |
| **Mount & play downloaded games / homebrew apps** | A `kstuff` build for your 14.xx firmware (e.g. [Fenix46/kstuff-ng-14.xx](https://github.com/Fenix46/kstuff-ng-14.xx) or [ReSo72/kstuff-1440](https://github.com/ReSo72/kstuff-1440)) **+** `ShadowMountPlus` ([Fenix46/ShadowMountPlus-14.23](https://github.com/Fenix46/ShadowMountPlus-14.23)) or [Kraken Mount](https://github.com/quer3q/kraken-mount). |
| **Native TV app (`PPSA99177_1440.zip`)** | Same `kstuff` **+** `ShadowMountPlus` or `Kraken Mount` setup as above. |

> **Note:** Orbit Store itself starts and downloads without `kstuff`, **but to mount and play downloaded games or launch
> homebrew apps / the TV app, you need `kstuff` and `ShadowMountPlus` (or `Kraken Mount`) running on your PS5.**

### Firmware support

| Firmware | Status | Notes |
|---|---|---|
| **14.00, 14.40** | ✅ Tested | Launch, Media-tab tile registration, UI, downloads and installation verified on a retail PS5 |
| **14.10, 14.20, 14.22, 14.23, 14.42** | 🟡 Untested, likely to work | Covered by the same SDK kernel table and dynamic tile fallback |
| Below 14.00 (`1.00` – `13.60`) | ℹ️ Use upstream | The original [saawant12/orbit-store-ps5](https://github.com/saawant12/orbit-store-ps5) release already supports these firmwares (this build may also work if you want the `S0niSucks` catalogue feed) |

**Save your game before the first start.**

Not tested yet on real PS5 hardware: rest mode recovery, external exFAT USB storage, firmwares other than 14.40,
and migrating an existing v1.2.1 queue.

## Start

### Option 1 — Payload Manager (Recommended)

1. Open **Payload Manager → Settings → Manage Sources → Add Source**.
2. Enter this URL and press **Add**:
   ```text
   https://raw.githubusercontent.com/fynnnnnnn/orbit-store-ps5-14xx/main/payloads.json
   ```
3. Open **Get Payloads**, install **Orbit Store (14.00+)** and launch it. Future updates will also appear there automatically.
4. Open Orbit Store via the **Orbit Store** tile in the PS5 **Media** tab, or at `http://<PS5-IP>:34177` on your phone, PC or PS5 browser.

### Option 2 — Send directly to ELF loader (port 9021)

```powershell
powershell -ExecutionPolicy Bypass -File tools\send.ps1 <PS5-IP>
```

Then open Orbit Store via the **Orbit Store** tile in the **Media** tab, or at `http://<PS5-IP>:34177`.

### Option 3 — Native TV app (Games row)

1. Load a 14.xx-compatible `kstuff` and `ShadowMountPlus` or `Kraken Mount`.
2. Extract `PPSA99177_1440.zip` and copy the `PPSA99177/` folder to `/data/homebrew/PPSA99177/`.
3. Launch **Orbit Store** from the PS5 Games row.

## Add to TorBox

Connect TorBox in App settings and select a release from an enabled source.
When TorBox supports that source, choose **Add to TorBox** in the download options
to send the link to your account. Orbit checks for an existing web download
first. This action uses no local download slot and requires no destination drive.

**Added to TorBox** confirms that TorBox accepted the link. Once the file is
ready, open Debrid Manager with the same TorBox account and select the file
in your library. To have Orbit download the file to the PS5 itself, use
**Download via TorBox** instead.

## Build from source (Windows, without WSL or Docker)

The build uses portable tools in `..\..\HomeBrew\_toolchain` (or set `ORBIT_TOOLCHAIN`):

- `msys64` — Clang / LLD / LLVM tools
- `sdk1440` — [ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk) with 14.00–14.42 `crt1.o` and `prospero-lld.exe`
- `orbit/pacbrew` — [PacBrew](https://github.com/ps5-payload-dev/pacbrew-repo) v0.41.1 headers & static libs (`libcurl`, `libmicrohttpd`, `libarchive`, `openssl`, `lzma`, `bz2`, `zlib`, `zstd`, `psl`, `iconv`)
- `orbit/deps` — `7z2603-src.7z`, `unrarsrc-7.2.7.tar.gz`, `sqlite-amalgamation-3540100.zip`, `cjson/`, `cacert.pem`, `catalogue-v8.enc`

```powershell
npm.cmd ci                        # once: installs React/Vite web UI dependencies
python tools\test.py              # runs host C regression suites (ASan + UBSan; Linux CI adds TSan)
python tools\build.py --ui        # builds web UI, embeds catalogue & compiles orbit_store.elf
python tools\verify.py            # checks 14.xx offsets, own feeds, DT_NEEDED, SHA-256 & TV ZIP ELF
```

Pass `--pack-tv` to also repackage `PPSA99177_1440.zip` with the new `orbit_store.elf` (and `--tv-zip <path>` to
`verify.py` to enforce a byte-for-byte ELF match), or run a full release (tests, typecheck, build, verify, privacy
check, tag + GitHub release upload before pushing `main`) via:

```powershell
.\tools\publish.ps1 -Version 1.2.5 -Message "chore: bump version to 1.2.5"
```

## Feedback

Feedback is welcome — bugs, ideas, or test reports on other 14.xx firmwares:

- **Bugs and ideas:** [open an issue](https://github.com/fynnnnnnn/orbit-store-ps5-14xx/issues/new/choose)
- **Anything else:** Discord **`zxlx`**

## Safety

- Every release asset comes with a SHA-256 checksum in `SHA256SUMS` and `payloads.json`.
- Full source code for the PS5 payload and web UI is in this repository.
- Payloads run with full privileges on your console. Save your game before testing.

## Credits and licence

GPL-3.0-or-later, see [LICENSE](LICENSE) and [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

- Upstream application: [saawant12/orbit-store-ps5](https://github.com/saawant12/orbit-store-ps5) v1.9.7 (GPL-3.0-or-later)
- Community catalogue feed: [S0niSucks/orbit-store-ps5](https://github.com/S0niSucks/orbit-store-ps5) (`catalogue-r131`)
- Community homebrew catalogue API: [prosperostore.net](https://prosperostore.net) ([darkxex/ps5-homebrew-catalog](https://github.com/darkxex/ps5-homebrew-catalog))
- Toolchain & libraries: [ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk),
  [PacBrew](https://github.com/ps5-payload-dev/pacbrew-repo), 7-Zip, UnRAR, SQLite, cJSON, libcurl, OpenSSL,
  libmicrohttpd, libarchive, zlib, bzip2, xz

AI was used to write this software.
