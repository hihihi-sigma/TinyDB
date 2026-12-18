#!/usr/bin/env python3
import argparse
import csv
import json
import os
import subprocess
import sys
from datetime import datetime, timezone

#    python3 run_bench.py --mode btree


SCALES = [10_000, 100_000, 1_000_000, 10_000_000]
ENGINE_SRCS = [
    "src/table.c",
    "src/btree.c",
    "src/pager.c",
    "src/where.c",
    "src/parser.c",
    "src/execute.c",
    "src/input_buffer.c",
]


def build_bin(cc: str, cflags: list[str], bench_src: str, engine_srcs: list[str], out_bin: str) -> None:
    srcs = [bench_src] + [s for s in engine_srcs if os.path.exists(s)]
    missing = [s for s in engine_srcs if not os.path.exists(s)]
    if missing:
        print(f"[WARN] Skipped missing engine files: {missing}", file=sys.stderr)
    cmd = [cc, *cflags, *srcs, "-o", out_bin]
    print("[BUILD]", " ".join(cmd))
    subprocess.run(cmd, check=True)


def run_one_scale(bin_path: str, n: int, k: int, csv_path: str) -> tuple[str, dict[str, dict]]:
    print(f"[RUN] {bin_path} | N={n:,} | K={k:,}")
    subprocess.run([bin_path, str(n), str(k), csv_path], check=True)
    mode_name = ""
    metrics: dict[str, dict] = {}
    with open(csv_path, "r", newline="", encoding="utf-8") as f:
        for row in csv.DictReader(f):
            mode_name = row["mode"]
            metric = row["metric"]
            total_ms = float(row["total_ms"])
            avg_ns = float(row["avg_ns_per_op"])
            metrics[metric] = {
                "n_rows": int(row["n_rows"]),
                "k_ops": int(row["k_ops"]),
                "total_ms": total_ms,
                "avg_ns_per_op": avg_ns,
                "avg_us_per_op": round(avg_ns / 1000.0, 4),
            }
    if os.path.exists(csv_path):
        os.remove(csv_path)
    return mode_name, metrics


def load_or_init_json(path: str, scales: list[int]) -> dict:
    if os.path.exists(path):
        with open(path, "r", encoding="utf-8") as f:
            data = json.load(f)
            if "data" in data:
                return data
    return {
        "updated_at": datetime.now(timezone.utc).isoformat(),
        "scales": [str(s) for s in scales],
        "data": {},
    }


def main() -> None:
    parser = argparse.ArgumentParser(description="Chạy benchmark tách riêng btree / linear")
    parser.add_argument("--mode", choices=["btree", "linear", "all"], required=True, help="Chọn phần muốn chạy")
    parser.add_argument("--scales", nargs="+", type=int, default=SCALES)
    parser.add_argument("--k", type=int, default=500, help="Số query K cho các mốc < 1e7")
    parser.add_argument("--k-1e7", type=int, default=500, help="Số query K cho mốc 1e7")
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--cflags", nargs="*", default=["-O2", "-Wall", "-Wextra", "-Iinclude"])
    parser.add_argument("--engine-srcs", nargs="*", default=ENGINE_SRCS)
    parser.add_argument("--out", default="btree_linear_results.json")
    args = parser.parse_args()

    modes = ["btree", "linear"] if args.mode == "all" else [args.mode]
    ext = ".exe" if os.name == "nt" else ""
    result = load_or_init_json(args.out, args.scales)

    for m in modes:
        bench_src = f"bench_{m}.c"
        bin_path = f"./bench_{m}{ext}"
        build_bin(args.cc, args.cflags, bench_src, args.engine_srcs, bin_path)

        for n in args.scales:
            k_eff = args.k_1e7 if n >= 10_000_000 else args.k
            tmp_csv = f"_tmp_{m}_{n}.csv"
            mode_name, metrics = run_one_scale(bin_path, n, k_eff, tmp_csv)
            result["data"].setdefault(str(n), {})[mode_name] = metrics
            result["updated_at"] = datetime.now(timezone.utc).isoformat()
            with open(args.out, "w", encoding="utf-8") as f:
                json.dump(result, f, indent=2)
            print(f"[SAVED] mode={mode_name} N={n:,} -> {args.out}")


if __name__ == "__main__":
    main()