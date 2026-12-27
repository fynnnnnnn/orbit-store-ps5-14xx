#!/usr/bin/env python3
"""Native Windows build script for Orbit Store targeting PS5 FW 14.40 (../_toolchain/sdk1440).

Usage:
  python tools/build.py            # build orbit_store.elf (reuses dist/ and prebuilt 7z/unrar if present)
  python tools/build.py --ui       # also rebuild React/Vite UI and embedded headers
  python tools/build.py --pack-tv  # also repackage ../_toolchain/orbit/PPSA99177_1440.zip
"""
import argparse
import concurrent.futures
import hashlib
import os
import pathlib
import re
import shutil
import subprocess
import sys
import time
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
SDK = TOOLCHAIN / "sdk1440"
CLANG_BIN = TOOLCHAIN / "msys64" / "clang64" / "bin"
ORBIT_TC = TOOLCHAIN / "orbit"
PACBREW = ORBIT_TC / "pacbrew"
DEPS_CACHE = ORBIT_TC / "deps"

CLANG = str(CLANG_BIN / "clang.exe")
CLANGXX = str(CLANG_BIN / "clang++.exe")
LLVM_AR = str(CLANG_BIN / "llvm-ar.exe")
LLVM_OBJCOPY = str(CLANG_BIN / "llvm-objcopy.exe")
LLVM_STRIP = str(CLANG_BIN / "llvm-strip.exe")

ENV = os.environ.copy()
ENV["SCE_PROSPERO_SDK_DIR"] = str(SDK)
ENV["PATH"] = f"{SDK / 'bin'};{CLANG_BIN};{ENV.get('PATH', '')}"

PS5_BASE_FLAGS = [
    "--start-no-unused-arguments",
    "-target", "x86_64-sie-ps5",
    "-fvisibility-nodllstorageclass=default",
    "-isysroot", str(SDK),
    "-isystem", str(SDK / "target" / "include"),
    "-fno-stack-protector",
    "-fno-plt",
    "-femulated-tls",
    "--end-no-unused-arguments",
]

PS5_CXX_BASE_FLAGS = [
    "--start-no-unused-arguments",
    "-target", "x86_64-sie-ps5",
    "-fvisibility-nodllstorageclass=default",
    "-isysroot", str(SDK),
    "-stdlib++-isystem", str(SDK / "target" / "include" / "c++" / "v1"),
    "-fno-stack-protector",
    "-fno-plt",
    "-femulated-tls",
    "-frtti",
    "-fexceptions",
    "--end-no-unused-arguments",
]

PS5_LINK_BASE = [
    "--start-no-unused-arguments",
    "-target", "x86_64-sie-ps5",
    "-fvisibility-nodllstorageclass=default",
    "-isysroot", str(SDK),
    "-L", str(SDK / "target" / "lib"),
    "-L", str(PACBREW / "lib"),
    "-fno-stack-protector",
    "-fno-plt",
    "-femulated-tls",
    "-lc",
    "--end-no-unused-arguments",
]

PS5_LINK_TAIL = [
    "--start-no-unused-arguments",
    "--sysroot", str(SDK),
    "-lkernel_web",
    "-lSceLibcInternal",
    "-lSceNet",
    "--end-no-unused-arguments",
]


def run(cmd, cwd=ROOT):
    res = subprocess.run(cmd, cwd=cwd, env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"Command failed ({res.returncode}): {' '.join(cmd[:8])} ...\n{res.stdout}")
    return res.stdout


def compile_parallel(tasks, label, workers=None, dep_mtime=0.0):
    t0 = time.time()
    workers = workers or min(os.cpu_count() or 4, 8)
    todo = []
    for src_p, obj_p, cmd in tasks:
        obj_p.parent.mkdir(parents=True, exist_ok=True)
        newest_input = max(src_p.stat().st_mtime, dep_mtime)
        if obj_p.exists() and obj_p.stat().st_mtime >= newest_input:
            continue
        todo.append((src_p, obj_p, cmd))
    if not todo:
        print(f"[{label}] up to date ({len(tasks)} objects)")
        return
    print(f"[{label}] compiling {len(todo)}/{len(tasks)} objects ({workers} threads)...")
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
        futs = {ex.submit(run, cmd): src_p for src_p, _, cmd in todo}
        for fut in concurrent.futures.as_completed(futs):
            src_p = futs[fut]
            try:
                out = fut.result()
                if out.strip():
                    print(out.strip())
            except Exception as exc:
                print(f"ERROR compiling {src_p}:\n{exc}", file=sys.stderr)
                raise
    print(f"[{label}] done in {time.time() - t0:.1f}s")


def stage_deps():
    deps = ROOT / ".deps"
    deps.mkdir(exist_ok=True)
    if not (deps / "cjson").exists() and (DEPS_CACHE / "cjson").exists():
        shutil.copytree(DEPS_CACHE / "cjson", deps / "cjson")
    for name in ("cacert.pem", "7z2603-src.7z", "unrarsrc-7.2.7.tar.gz", "sqlite-amalgamation-3540100.zip"):
        if not (deps / name).exists() and (DEPS_CACHE / name).exists():
            shutil.copy2(DEPS_CACHE / name, deps / name)
    if not (ROOT / "catalog" / "catalog.enc").exists() and (DEPS_CACHE / "catalogue-v8.enc").exists():
        shutil.copy2(DEPS_CACHE / "catalogue-v8.enc", ROOT / "catalog" / "catalog.enc")

    run([sys.executable, "tools/bootstrap.py"])
    if not (deps / "sqlite" / "sqlite3.c").exists():
        run([sys.executable, "tools/build-sqlite.py"])

    tar = r"C:\Windows\System32\tar.exe"
    if not (deps / "7zip" / "CPP" / "7zip" / "Bundles" / "Format7zF" / "makefile.gcc").exists():
        (deps / "7zip").mkdir(exist_ok=True)
        run([tar, "-xf", str(deps / "7z2603-src.7z"), "-C", str(deps / "7zip")])
        run([sys.executable, "tools/patch-7zip.py"])
    if not (deps / "unrar" / "dll.cpp").exists():
        run([tar, "-xzf", str(deps / "unrarsrc-7.2.7.tar.gz"), "-C", str(deps)])
        run([sys.executable, "tools/patch-unrar.py"])


def build_ui(force=False):
    if force or not (ROOT / "dist" / "index.html").exists():
        print("[ui] building React/Vite bundle...")
        run([str(ROOT / "node_modules" / ".bin" / "tsc.cmd"), "-b"])
        run([str(ROOT / "node_modules" / ".bin" / "vite.cmd"), "build"])
    if force or not (ROOT / "build" / "generated" / "catalog.h").exists():
        print("[gen] embedding UI, catalogue, launcher & messages...")
        run([sys.executable, "tools/embed.py"])
        run([sys.executable, "tools/embed-launcher.py"])
        run([sys.executable, "tools/embed-messages.py"])


def parse_7zip_objs():
    arc_mak = (ROOT / ".deps" / "7zip" / "CPP" / "7zip" / "Bundles" / "Format7zF" / "Arc_gcc.mak").read_text()
    groups = {}
    cur = None
    in_rar = False
    for raw in arc_mak.splitlines():
        line = raw.strip()
        if line.startswith("ifndef DISABLE_RAR"):
            in_rar = True
            continue
        if line == "endif" and in_rar:
            in_rar = False
            continue
        if in_rar:
            continue
        m = re.match(r"^([A-Z0-9_]+)\s*(\+?=)", line)
        if m:
            cur = m.group(1)
            groups[cur] = [] if m.group(2) == "=" else groups.get(cur, [])
            line = line[m.end():].strip()
        if cur:
            for om in re.finditer(r"\$O/([A-Za-z0-9_]+)\.o", line):
                groups[cur].append(om.group(1))
            if not raw.rstrip().endswith("\\"):
                cur = None

    wanted = [
        "C_OBJS", "COMMON_OBJS", "WIN_OBJS", "7ZIP_COMMON_OBJS",
        "AR_COMMON_OBJS", "7Z_OBJS", "ZIP_OBJS", "COMPRESS_OBJS", "CRYPTO_OBJS",
    ]
    names = [n for g in wanted for n in groups.get(g, [])] + ["ArchiveExports", "MyWindows"]
    zroot = ROOT / ".deps" / "7zip"
    search_dirs = [
        zroot / "C", zroot / "CPP" / "Common", zroot / "CPP" / "Windows",
        zroot / "CPP" / "7zip" / "Common", zroot / "CPP" / "7zip" / "Archive",
        zroot / "CPP" / "7zip" / "Archive" / "Common", zroot / "CPP" / "7zip" / "Archive" / "7z",
        zroot / "CPP" / "7zip" / "Archive" / "Zip", zroot / "CPP" / "7zip" / "Compress",
        zroot / "CPP" / "7zip" / "Crypto",
    ]
    stem_map = {}
    for d in search_dirs:
        if d.exists():
            for f in d.iterdir():
                if f.is_file() and f.suffix in (".c", ".cpp"):
                    stem_map.setdefault(f.stem, f)
    return [(name, stem_map[name]) for name in dict.fromkeys(names)]


def build_7zip():
    out_dir = ROOT / ".deps" / "7zip-ps5"
    lib_path = out_dir / "liborbit7zip.a"
    cached = ORBIT_TC / "prebuilt" / "liborbit7zip.a"
    if not lib_path.exists() and cached.exists():
        out_dir.mkdir(parents=True, exist_ok=True)
        shutil.copy2(cached, lib_path)
    if lib_path.exists():
        print(f"[7zip] using {lib_path.name} ({lib_path.stat().st_size:,} bytes)")
        return lib_path
    out_dir.mkdir(parents=True, exist_ok=True)
    common = [
        "-O2", "-DNDEBUG", "-D_REENTRANT", "-D_FILE_OFFSET_BITS=64", "-D_LARGEFILE_SOURCE",
        "-DZ7_ST", "-DORBIT7ZIP_PS5", "-fPIC", "-ffunction-sections", "-fdata-sections", "-w",
    ]
    tasks, objs = [], []
    for name, sp in parse_7zip_objs():
        op = out_dir / f"{name}.o"
        objs.append(op)
        cmd = ([CLANG, *PS5_BASE_FLAGS] if sp.suffix == ".c" else [CLANGXX, *PS5_CXX_BASE_FLAGS]) + [*common, "-c", str(sp), "-o", str(op)]
        tasks.append((sp, op, cmd))
    compile_parallel(tasks, "7zip")
    run([LLVM_AR, "rcs", str(lib_path), *[str(o) for o in objs]])
    renames = []
    for sym in ("Alloc", "Construct", "DecodeSymbol", "Free", "Init", "MakeEscFreq", "Update1", "Update1_0", "Update2"):
        renames.extend(["--redefine-sym", f"Ppmd8_{sym}=Orbit7zip_Ppmd8_{sym}"])
    run([LLVM_OBJCOPY, *renames, str(lib_path)])
    return lib_path


def build_unrar():
    out_dir = ROOT / ".deps" / "unrar-ps5"
    lib_path = out_dir / "liborbitunrar.a"
    cached = ORBIT_TC / "prebuilt" / "liborbitunrar.a"
    if not lib_path.exists() and cached.exists():
        out_dir.mkdir(parents=True, exist_ok=True)
        shutil.copy2(cached, lib_path)
    if lib_path.exists():
        print(f"[unrar] using {lib_path.name} ({lib_path.stat().st_size:,} bytes)")
        return lib_path
    out_dir.mkdir(parents=True, exist_ok=True)
    names = (
        "rar strlist strfn pathfn smallfn global file filefn filcreat archive arcread unicode system "
        "crypt crc rawread encname resource match timefn rdwrfn consio options errhnd rarvm secpassword "
        "rijndael getbits sha1 sha256 blake2s hash extinfo extract volume list find unpack headers "
        "threadpool rs16 cmddata ui largepage filestr scantree dll qopen"
    ).split()
    flags = [
        "-O3", "-std=c++11", "-w", "-DRARDLL", "-DRAR_SMP", "-D_FILE_OFFSET_BITS=64",
        "-D_LARGEFILE_SOURCE", "-DORBIT_PS5_CPU", "-ffunction-sections", "-fdata-sections",
    ]
    tasks, objs = [], []
    for name in names:
        sp = ROOT / ".deps" / "unrar" / f"{name}.cpp"
        op = out_dir / f"{name}.o"
        objs.append(op)
        tasks.append((sp, op, [CLANGXX, *PS5_CXX_BASE_FLAGS, *flags, "-c", str(sp), "-o", str(op)]))
    compile_parallel(tasks, "unrar")
    run([LLVM_AR, "rcs", str(lib_path), *[str(o) for o in objs]])
    return lib_path


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ui", action="store_true", help="Rebuild React/Vite UI and embedded headers")
    ap.add_argument("--pack-tv", action="store_true", help="Repackage PPSA99177_1440.zip in ../_toolchain/orbit/")
    args = ap.parse_args()

    stage_deps()
    build_ui(force=args.ui)

    bdir = ROOT / "build" / "ps5"
    bdir.mkdir(parents=True, exist_ok=True)
    lib7z = build_7zip()
    libunrar = build_unrar()

    sqlite_src, sqlite_obj = ROOT / ".deps" / "sqlite" / "sqlite3.c", bdir / "sqlite-ps5.o"
    sz_src, sz_obj = ROOT / "backend" / "sevenzip.cpp", bdir / "sevenzip-ps5.o"
    ur_src, ur_obj = ROOT / "backend" / "unrar.cpp", bdir / "unrar-ps5.o"
    compile_parallel([
        (sqlite_src, sqlite_obj, [
            CLANG, *PS5_BASE_FLAGS, "-O2",
            "-DSQLITE_OMIT_LOAD_EXTENSION", "-DSQLITE_OMIT_SHARED_CACHE",
            "-DSQLITE_THREADSAFE=1", "-DSQLITE_TEMP_STORE=3", "-DSQLITE_DEFAULT_MEMSTATUS=0",
            "-c", str(sqlite_src), "-o", str(sqlite_obj),
        ]),
        (sz_src, sz_obj, [
            CLANGXX, *PS5_CXX_BASE_FLAGS, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
            f"-I{ROOT / '.deps' / '7zip' / 'CPP'}", "-c", str(sz_src), "-o", str(sz_obj),
        ]),
        (ur_src, ur_obj, [
            CLANGXX, *PS5_CXX_BASE_FLAGS, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
            "-Wno-unused-parameter", "-Wno-dangling-else", "-Wno-logical-op-parentheses",
            "-Wno-switch", "-Wno-unused-function", "-Wno-unused-variable",
            "-Wno-unused-but-set-variable", "-Wno-deprecated-copy",
            "-Wno-missing-field-initializers", "-Wno-sign-compare",
            f"-I{ROOT / 'backend'}", "-isystem", str(ROOT / ".deps" / "unrar"),
            "-DRARDLL", "-DRAR_SMP", "-D_FILE_OFFSET_BITS=64", "-D_LARGEFILE_SOURCE",
            "-c", str(ur_src), "-o", str(ur_obj),
        ]),
    ], "bridges")

    c_sources = sorted((ROOT / "backend").glob("*.c")) + [
        ROOT / ".deps" / "cjson" / "cJSON.c",
        ROOT / "launcher" / "install.c",
        ROOT / "launcher" / "platform_ps5.c",
    ]
    cflags = [
        "-std=c11", "-O2", "-g", "-Wall", "-Wextra", "-Wno-misleading-indentation",
        "-Wno-unreachable-code-generic-assoc",
        "-D_FILE_OFFSET_BITS=64", "-DORBIT_INSTALL_LAUNCHER", "-DCURL_STATICLIB",
        f"-I{ROOT / 'backend'}", f"-I{ROOT / 'launcher'}",
        f"-I{ROOT / '.deps' / 'cjson'}", f"-I{ROOT / '.deps' / 'sqlite'}",
        f"-I{ROOT / 'build' / 'generated'}", f"-I{PACBREW / 'include'}",
    ]
    c_tasks, c_objs = [], []
    for sp in c_sources:
        op = bdir / f"c_{sp.relative_to(ROOT).as_posix().replace('/', '_')}.o"
        c_objs.append(op)
        c_tasks.append((sp, op, [CLANG, *PS5_BASE_FLAGS, *cflags, "-c", str(sp), "-o", str(op)]))
    hdr_files = (
        list((ROOT / "backend").glob("*.h"))
        + list((ROOT / "launcher").glob("*.h"))
        + list((ROOT / "build" / "generated").glob("*.h"))
    )
    hdr_mtime = max((h.stat().st_mtime for h in hdr_files if h.exists()), default=0.0)
    compile_parallel(c_tasks, "orbit-c", dep_mtime=hdr_mtime)

    archive_libs = [
        str(sqlite_obj), "-larchive", "-llzma", "-lzstd", "-lbz2", "-lz",
        str(sz_obj), "-Wl,--whole-archive", str(lib7z), "-Wl,--no-whole-archive",
        str(ur_obj), str(libunrar), "-lc++", "-lc++abi", "-lunwind",
    ]
    launcher_libs = ["-Wl,--push-state,--no-as-needed", "-lSceIpmi", "-Wl,--pop-state", "-lSceAppInstUtil"]
    payload_libs = [
        "-Wl,--start-group",
        "-lcurl", "-lmicrohttpd", "-lpsl", "-lssl", "-lcrypto", "-lzstd", "-lz", "-liconv",
        *archive_libs,
        "-Wl,--end-group",
        *launcher_libs,
    ]
    fs_wraps = [
        "-Wl,--wrap=openat", "-Wl,--wrap=mkdirat", "-Wl,--wrap=fstatat",
        "-Wl,--wrap=linkat", "-Wl,--wrap=renameat", "-Wl,--wrap=unlinkat", "-Wl,--wrap=futimens",
    ]

    runtime_elf = ROOT / "build" / "orbit_runtime.elf"
    print("[link] build/orbit_runtime.elf ...")
    run([CLANG, *PS5_LINK_BASE, *[str(o) for o in c_objs], *payload_libs, *fs_wraps, "-o", str(runtime_elf), *PS5_LINK_TAIL])
    run([LLVM_STRIP, "--strip-debug", str(runtime_elf)])

    embed_objs = []
    for sp in (ROOT / "backend" / "main.c", ROOT / "launcher" / "runtime_image.c"):
        op = bdir / f"embed_{sp.stem}.o"
        embed_objs.append(op)
        run([CLANG, *PS5_BASE_FLAGS, *cflags, "-DORBIT_EMBED_RUNTIME", "-c", str(sp), "-o", str(op)])
    final_objs = [o for o in c_objs if o.name != "c_backend_main.c.o"] + embed_objs

    store_elf = ROOT / "orbit_store.elf"
    print("[link] orbit_store.elf ...")
    run([CLANG, *PS5_LINK_BASE, *[str(o) for o in final_objs], *payload_libs, *fs_wraps, "-o", str(store_elf), *PS5_LINK_TAIL])
    run([LLVM_STRIP, "--strip-debug", str(store_elf)])
    digest = hashlib.sha256(store_elf.read_bytes()).hexdigest()
    print(f"[done] orbit_store.elf: {store_elf.stat().st_size:,} bytes | SHA-256 {digest}")

    if args.pack_tv:
        src_zip = DEPS_CACHE / "PPSA99177.zip"
        dst_zip = ORBIT_TC / "PPSA99177_1440.zip"
        elf_bytes = store_elf.read_bytes()
        ver_match = re.search(r'#define\s+ORBIT_VERSION\s+"([^"]+)"', (ROOT / "backend" / "orbit.h").read_text())
        ver_bytes = ((ver_match.group(1) if ver_match else "1.0.0") + "\n").encode("utf-8")
        with zipfile.ZipFile(src_zip, "r") as zin, zipfile.ZipFile(dst_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zout:
            for item in zin.infolist():
                if item.filename == "PPSA99177/orbit/orbit_store.elf":
                    zout.writestr(item, elf_bytes)
                elif item.filename == "PPSA99177/orbit/version.txt":
                    zout.writestr(item, ver_bytes)
                else:
                    zout.writestr(item, zin.read(item.filename))
        print(f"[tv] repackaged {dst_zip} ({dst_zip.stat().st_size:,} bytes)")


if __name__ == "__main__":
    main()
