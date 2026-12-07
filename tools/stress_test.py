"""Runs one CTest-registered test executable many times in parallel, optionally under extra CPU and disk load.

Every repetition goes through tests/run_test.cmake with its own log directory, so each run leaves its complete
console output and QtTest result on disk; failed runs are additionally copied to <out>/qtest-failures/.

    python tools/stress_test.py --exe build/tests/Debug/test_recorder.exe --runs 200 --jobs 8 --cpu-load 4 \
        --disk-load 2 --out build/stress/test_recorder

Prints one line per finished run and a summary (passed / failed and the failing run directories).
"""
from __future__ import annotations

import argparse
import concurrent.futures
import os
import pathlib
import shutil
import subprocess
import sys
import threading
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent


def disk_burner(stop: threading.Event, folder: pathlib.Path, index: int) -> None:
    folder.mkdir(parents=True, exist_ok=True)
    block = os.urandom(1 << 20)
    path = folder / f"load-{index}.bin"
    while not stop.is_set():
        with open(path, "wb") as f:
            for _ in range(64):
                if stop.is_set():
                    break
                f.write(block)
            f.flush()
            os.fsync(f.fileno())
    path.unlink(missing_ok=True)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--runs", type=int, default=200)
    ap.add_argument("--jobs", type=int, default=8)
    ap.add_argument("--cpu-load", type=int, default=0, help="busy processes running alongside")
    ap.add_argument("--disk-load", type=int, default=0, help="threads rewriting 64 MiB files with fsync")
    ap.add_argument("--out", required=True)
    ap.add_argument("--cmake", default="cmake")
    ap.add_argument("--timeout", type=int, default=300)
    args = ap.parse_args()

    exe = pathlib.Path(args.exe).resolve()
    out = pathlib.Path(args.out).resolve()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    script = ROOT / "tests" / "run_test.cmake"
    name = exe.stem

    stop = threading.Event()
    burners: list[subprocess.Popen] = []
    for _ in range(args.cpu_load):
        burners.append(subprocess.Popen([sys.executable, "-c",
            "import itertools\nx=0\nfor i in itertools.count(): x=(x*31+i)&0xFFFFFFFF"]))
    disk_threads = [threading.Thread(target=disk_burner, args=(stop, out / "load", i), daemon=True)
                    for i in range(args.disk_load)]
    for t in disk_threads:
        t.start()

    def run(index: int) -> tuple[int, bool, float, str]:
        run_dir = out / f"run-{index:04d}"
        run_dir.mkdir()
        env = dict(os.environ)
        env["ST_TEST_LOG_DIR"] = str(run_dir)
        env["ST_TEST_TIMEOUT"] = str(args.timeout)
        started = time.monotonic()
        proc = subprocess.run([args.cmake, f"-DEXE={exe}", f"-DNAME={name}", f"-DLOG_DIR={out}", "-DQTEST=ON",
                               "-P", str(script)], cwd=run_dir, env=env, capture_output=True, text=True,
                              errors="replace")
        return index, proc.returncode == 0, time.monotonic() - started, str(run_dir)

    failures: list[str] = []
    passed = 0
    durations: list[float] = []
    t0 = time.monotonic()
    try:
        with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
            for index, ok, seconds, run_dir in pool.map(run, range(1, args.runs + 1)):
                durations.append(seconds)
                if ok:
                    passed += 1
                else:
                    failures.append(run_dir)
                print(f"run {index:4d}: {'pass' if ok else 'FAIL'} {seconds:6.2f} s", flush=True)
    finally:
        stop.set()
        for p in burners:
            p.kill()
        for t in disk_threads:
            t.join(timeout=30)
    total = time.monotonic() - t0
    durations.sort()
    print(f"\n{name}: {args.runs} runs, {args.jobs} parallel, cpu load {args.cpu_load}, disk load {args.disk_load}: "
          f"{passed} passed, {len(failures)} failed in {total:.0f} s; run time median {durations[len(durations)//2]:.2f} s, "
          f"max {durations[-1]:.2f} s")
    for f in failures:
        print(f"  failed: {f}")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
