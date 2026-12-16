# SPDX-License-Identifier: MIT
"""Compare zrbench against the reference Zopfli CLI on a corpus.

Zopfli is only used as an external binary; results are cached in a JSON file
next to the corpus because Zopfli is slow and single-threaded.
"""
import argparse
import json
import os
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


def run_zopfli(zopfli, path, iterations):
    t0 = time.perf_counter()
    proc = subprocess.run([zopfli, "--deflate", f"--i{iterations}", "-c", str(path)],
                          stdout=subprocess.PIPE, check=True)
    return {"bytes": len(proc.stdout), "seconds": time.perf_counter() - t0}


def run_zrbench(zrbench, path, iterations):
    proc = subprocess.run([zrbench, "-i", str(iterations), str(path)],
                          stdout=subprocess.PIPE, text=True, check=True)
    fields = proc.stdout.strip().splitlines()[-1].split("\t")
    return {"bytes": int(fields[2]), "seconds": float(fields[3])}


def load_cache(path):
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}


def fmt_time(s):
    return f"{s:.3f}"


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--zrbench", required=True, help="path to zrbench executable")
    ap.add_argument("--zopfli", required=True, help="path to reference zopfli executable")
    ap.add_argument("--iterations", type=int, default=15)
    ap.add_argument("--corpus", required=True, help="directory, scanned recursively")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 1,
                    help="parallel zopfli processes (default: CPU count)")
    ap.add_argument("--skip-zopfli-cache", action="store_true",
                    help="ignore cached zopfli results and recompute them")
    args = ap.parse_args()
    args.zopfli = os.path.abspath(args.zopfli)
    args.zrbench = os.path.abspath(args.zrbench)

    corpus = Path(args.corpus).resolve()
    files = sorted(p for p in corpus.rglob("*") if p.is_file() and p.suffix != ".json")
    cache_path = corpus.parent / (corpus.name + ".zopfli-cache.json")
    cache = {} if args.skip_zopfli_cache else load_cache(cache_path)

    def key(p):
        st = p.stat()
        return f"{p.relative_to(corpus).as_posix()}|{st.st_size}|{st.st_mtime_ns}|{args.iterations}"

    todo = [p for p in files if key(p) not in cache]
    if todo:
        print(f"running zopfli on {len(todo)} file(s), {args.jobs} job(s)...", file=sys.stderr)
        with ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
            for p, res in zip(todo, pool.map(lambda p: run_zopfli(args.zopfli, p, args.iterations), todo)):
                cache[key(p)] = res
        cache_path.write_text(json.dumps(cache, indent=1), encoding="utf-8")

    print("| file | input | zopfli bytes | zr bytes | zr/zopfli size | zopfli s | zr s | speedup |")
    print("|---|---:|---:|---:|---:|---:|---:|---:|")
    tot = dict(inp=0, zf=0, zr=0, zfs=0.0, zrs=0.0)
    for p in files:
        zf = cache[key(p)]
        zr = run_zrbench(args.zrbench, p, args.iterations)  # sequential for clean timing
        size = p.stat().st_size
        tot["inp"] += size
        tot["zf"] += zf["bytes"]
        tot["zr"] += zr["bytes"]
        tot["zfs"] += zf["seconds"]
        tot["zrs"] += zr["seconds"]
        print(row(p.relative_to(corpus).as_posix(), size, zf, zr))
    print(row("**TOTAL**", tot["inp"], {"bytes": tot["zf"], "seconds": tot["zfs"]},
              {"bytes": tot["zr"], "seconds": tot["zrs"]}))


def row(name, size, zf, zr):
    ratio = 100.0 * zr["bytes"] / zf["bytes"] if zf["bytes"] else float("nan")
    speed = zf["seconds"] / zr["seconds"] if zr["seconds"] > 0 else float("inf")
    return (f"| {name} | {size} | {zf['bytes']} | {zr['bytes']} | {ratio:.2f}% | "
            f"{fmt_time(zf['seconds'])} | {fmt_time(zr['seconds'])} | {speed:.2f}x |")


if __name__ == "__main__":
    main()
