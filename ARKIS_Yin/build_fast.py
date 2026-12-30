"""
Build the engine for this PC, tuned by its own test run (about 1 minute):  python chess_engine/build_fast.py

The compiler first builds a version that counts what the search really does, runs it, and then builds the final one with
those counts: the same moves, roughly a quarter faster than the plain CMake build. Every build must search exactly the
same number of positions, or nothing is installed. --portable builds for any PC with AVX2 (tournaments, rating lists).
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCES = sorted((HERE / "src").glob("*.cpp"))
WORK = HERE / "build" / "fast"


def run(*cmd):
    p = subprocess.run([str(c) for c in cmd], cwd=WORK, capture_output=True, text=True)
    if p.returncode:
        sys.exit(f"failed: {' '.join(map(str, cmd[:3]))} ...\n{p.stderr[-3000:]}")
    return p.stdout


def build(exe, flags, link=()):
    with ThreadPoolExecutor() as ex:
        list(ex.map(lambda s: run("g++", "-std=c++20", "-O3", *flags, "-c", s, "-o", f"{s.stem}.o"), SOURCES))
    run("g++", *link, "-static", *(f"{s.stem}.o" for s in SOURCES), "-o", exe)


def bench(exe):
    nodes, nps = re.search(r"(\d+) nodes (\d+) nps", run(WORK / exe, "bench", "11")).groups()
    print(f"{exe:14} {nodes} positions, {int(nps):,} per second")
    return nodes


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--portable", action="store_true")
    ap.add_argument("--out", default="")
    a = ap.parse_args()
    cpu = ["-mavx2", "-mbmi", "-mbmi2", "-mpopcnt", "-mfma"] if a.portable else ["-march=native"]
    out = Path(a.out or HERE / "build" / ("arkis_engine_portable.exe" if a.portable else "arkis_engine.exe"))
    shutil.rmtree(WORK, ignore_errors=True)
    WORK.mkdir(parents=True)
    build("counting.exe", [*cpu, "-fprofile-generate", "-fprofile-update=atomic"], ["-fprofile-generate"])
    expected = bench("counting.exe")
    build("final.exe", [*cpu, "-fprofile-use", "-fprofile-correction", "-Wno-missing-profile"])
    if bench("final.exe") != expected:
        sys.exit("the tuned build searches differently: not installed")
    old = out.with_suffix(".old.exe")
    if out.exists():                       # Windows lets a running program be renamed, not overwritten
        try:
            old.unlink(missing_ok=True)
        except PermissionError:
            old = out.with_suffix(f".old{os.getpid()}.exe")
        out.rename(old)
    shutil.copy2(WORK / "final.exe", out)
    shutil.rmtree(WORK, ignore_errors=True)
    try:
        old.unlink(missing_ok=True)
    except PermissionError:
        print(f"the previous engine is still running; {old.name} can be deleted later")
    print("installed:", out)
