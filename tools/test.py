#!/usr/bin/env python3
"""Builds and runs C regression tests with ASan+UBSan (and TSan on POSIX hosts)."""
import os
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
BUILD_DIR = ROOT / "build" / "tests"
IS_WIN = os.name == "nt"

TESTS = [
    ("test_state", ["tests/test_state.c", ".deps/cjson/cJSON.c", "backend/download_policy.c"]),
    ("test_homebrew", ["tests/test_homebrew.c", ".deps/cjson/cJSON.c"]),
    ("test_transfer", ["tests/test_transfer.c", ".deps/cjson/cJSON.c", "backend/download_policy.c"]),
    ("test_art", ["tests/test_art.c", ".deps/cjson/cJSON.c"]),
    ("test_debrid", ["tests/test_debrid.c", ".deps/cjson/cJSON.c"]),
]


def find_clang():
    candidates = [os.environ.get("ORBIT_TEST_CC")]
    if IS_WIN:
        tc_env = os.environ.get("ORBIT_TOOLCHAIN")
        tc_roots = [pathlib.Path(tc_env)] if tc_env else [
            ROOT.parent / "HomeBrew" / "_toolchain",
            ROOT.parent.parent / "HomeBrew" / "_toolchain",
            ROOT.parent / "_toolchain",
        ]
        for tc in tc_roots:
            candidates.append(str(tc / "msys64" / "clang64" / "bin" / "clang.exe"))
    candidates.append(shutil.which("clang"))
    for c in candidates:
        if c and pathlib.Path(c).exists():
            return str(c)
    sys.exit("ERROR: clang not found. Set ORBIT_TEST_CC or install clang.")


def run_suite(cc, label, sanitizer_flags, extra_env):
    print(f"\n=== Running regression suite [{label}] ({' '.join(sanitizer_flags)}) ===")
    BUILD_DIR.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    cc_dir = str(pathlib.Path(cc).parent)
    env["PATH"] = cc_dir + os.pathsep + env.get("PATH", "")
    env.update(extra_env)

    common = [
        cc,
        "-std=c11",
        "-D_FILE_OFFSET_BITS=64",
        "-DORBIT_DESKTOP",
        "-DORBIT_TEST",
        "-fno-omit-frame-pointer",
        "-g",
        "-O1",
        "-Wall",
        "-Wextra",
        "-Wno-unused-function",
        "-I", str(ROOT / "tests" / "test_shim"),
        "-I", str(ROOT / "backend"),
        "-I", str(ROOT / ".deps" / "cjson"),
        *sanitizer_flags,
    ]
    libs = ["-lpthread"]
    if not IS_WIN:
        libs.append("-lm")

    for name, sources in TESTS:
        out = BUILD_DIR / f"{name}_{label}{'.exe' if IS_WIN else ''}"
        cmd = [*common, *[str(ROOT / s) for s in sources], *libs, "-o", str(out)]
        print(f"[build] {name} ({label}) ...")
        r = subprocess.run(cmd, env=env)
        if r.returncode != 0:
            sys.exit(f"FAIL: compilation failed for {name} ({label})")
        print(f"[run]   {name} ({label}) ...")
        r = subprocess.run([str(out)], env=env)
        if r.returncode != 0:
            sys.exit(f"FAIL: test failed for {name} ({label}) with exit code {r.returncode}")


def main():
    cc = find_clang()
    print(f"[test] using compiler: {cc}")
    asan_env = {
        "ASAN_OPTIONS": "halt_on_error=1:abort_on_error=1" + (":detect_leaks=0" if IS_WIN else ":detect_leaks=1"),
        "UBSAN_OPTIONS": "print_stacktrace=1:halt_on_error=1",
    }
    run_suite(cc, "asan_ubsan", ["-fsanitize=address,undefined"], asan_env)

    if not IS_WIN:
        tsan_env = {"TSAN_OPTIONS": "halt_on_error=1"}
        run_suite(cc, "tsan", ["-fsanitize=thread"], tsan_env)
    else:
        print("\n[note] ThreadSanitizer (-fsanitize=thread) is unsupported on Windows x86_64-w64-windows-gnu; "
              "run tools/test.py on Linux/macOS for the separate TSan pass.")

    print("\nALL REGRESSION SUITES PASSED")


if __name__ == "__main__":
    main()
