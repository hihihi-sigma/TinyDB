#!/usr/bin/env python3
import argparse
import csv
import json
import os
import subprocess
import sys
from datetime import datetime, timezone

BENCH_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT_DIR = os.path.abspath(os.path.join(BENCH_DIR, ".."))
INC_DIR = os.path.join(ROOT_DIR, "include")
BUILD_DIR = os.path.join(ROOT_DIR, "build")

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


def resolve_root_path(path: str) -> str:
    if os.path.isabs(path):
        return path
    return os.path.normpath(os.path.join(ROOT_DIR, path))


def build_bin(cc: str, cflags: list[str], bench_src: str, engine_srcs: list[str], out_bin: str) -> None:
    resolved_bench = resolve_root_path(bench_src)
    if not os.path.exists(resolved_bench):
        raise FileNotFoundError(f"Missing benchmark source: {resolved_bench}")

    resolved_engines = [resolve_root_path(s) for s in engine_srcs]
    srcs = [resolved_bench] + [s for s in resolved_engines if os.path.exists(s)]
    missing = [s for s in engine_srcs if not os.path.exists(resolve_root_path(s))]
    if missing:
        print(f"[WARN] Skipped missing engine files: {missing}", file=sys.stderr)

    effective_cflags = list(cflags)
    include_flag = f"-I{INC_DIR}"
    if include_flag not in effective_cflags and "-Iinclude" not in effective_cflags:
        effective_cflags.append(include_flag)

    cmd = [cc, *effective_cflags, *srcs, "-o", out_bin]
    if os.name == "nt" and "-lpsapi" not in cmd:
        cmd.append("-lpsapi")

    os.makedirs(os.path.dirname(os.path.abspath(out_bin)), exist_ok=True)
    print("[BUILD]", " ".join(cmd))
    subprocess.run(cmd, cwd=ROOT_DIR, check=True)


def _to_int(val: str | None) -> int | None:
    if val is None or val == "":
        return None
    return int(float(val))


def run_one_scale(bin_path: str, mode_fallback: str, n: int, k: int, csv_path: str) -> tuple[str, dict[str, dict]]:
    print(f"[RUN] {bin_path} | N={n:,} | K={k:,}")
    subprocess.run([bin_path, str(n), str(k), csv_path], cwd=ROOT_DIR, check=True)
    mode_name = mode_fallback
    metrics: dict[str, dict] = {}
    with open(csv_path, "r", newline="", encoding="utf-8") as f:
        for row in csv.DictReader(f):
            raw_mode = (row.get("mode") or mode_fallback).strip().lower()
            mode_name = "linear" if "linear" in raw_mode else "btree"
            metric = row["metric"].strip()
            ops_raw = row.get("ops") or row.get("k_ops") or "0"
            ops = int(float(ops_raw))
            total_ms = float(row["total_ms"])
            avg_ns = float(row["avg_ns_per_op"])
            entry = {
                "n_rows": int(float(row["n_rows"])),
                "k_ops": ops,
                "total_ms": total_ms,
                "avg_ns_per_op": avg_ns,
                "avg_us_per_op": round(avg_ns / 1000.0, 4),
            }
            for stat_col in ("reads", "writes", "seeks", "allocs", "gets"):
                parsed = _to_int(row.get(stat_col))
                if parsed is not None:
                    entry[stat_col] = parsed
            metrics[metric] = entry

    if "insert_total" not in metrics and "insert" in metrics and "close_flush" in metrics:
        ins = metrics["insert"]
        fl = metrics["close_flush"]
        ops = ins["k_ops"] or fl["k_ops"] or n
        total_ms = ins["total_ms"] + fl["total_ms"]
        avg_ns = (total_ms * 1e6 / ops) if ops > 0 else 0.0
        metrics["insert_total"] = {
            "n_rows": n,
            "k_ops": ops,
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
            if isinstance(data, dict) and "data" in data:
                return data
    return {
        "updated_at": datetime.now(timezone.utc).isoformat(),
        "scales": [str(s) for s in scales],
        "data": {},
    }


def write_json_atomic(path: str, payload: dict) -> None:
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    tmp_path = path + ".tmp"
    with open(tmp_path, "w", encoding="utf-8") as f:
        json.dump(payload, f, indent=2)
    os.replace(tmp_path, path)


def main() -> None:
    os.makedirs(BUILD_DIR, exist_ok=True)
    default_out = os.path.join(BENCH_DIR, "btree_linear_results.json")

    parser = argparse.ArgumentParser(description="Chay benchmark tach rieng btree / linear")
    parser.add_argument("--mode", choices=["btree", "linear", "all"], required=True)
    parser.add_argument("--scales", nargs="+", type=int, default=SCALES)
    parser.add_argument("--k", type=int, default=500)
    parser.add_argument("--k-1e7", type=int, default=500)
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--cflags", nargs="*", default=["-O2", "-Wall", "-Wextra", f"-I{INC_DIR}", "-DTINYDB_STATS"])
    parser.add_argument("--engine-srcs", nargs="*", default=ENGINE_SRCS)
    parser.add_argument("--out", default=default_out)
    args = parser.parse_args()

    out_path = resolve_root_path(args.out)
    modes = ["btree", "linear"] if args.mode == "all" else [args.mode]
    ext = ".exe" if os.name == "nt" else ""
    result = load_or_init_json(out_path, args.scales)

    for m in modes:
        bench_src = os.path.join("benchmark", f"bench_{m}.c")
        bin_path = os.path.join(BUILD_DIR, f"bench_{m}{ext}")
        build_bin(args.cc, args.cflags, bench_src, args.engine_srcs, bin_path)

        for n in args.scales:
            k_eff = args.k_1e7 if n >= 10_000_000 else args.k
            tmp_csv = os.path.join(BUILD_DIR, f"_tmp_{m}_{n}.csv")
            mode_name, metrics = run_one_scale(bin_path, m, n, k_eff, tmp_csv)
            result["data"].setdefault(str(n), {})[mode_name] = metrics
            result["updated_at"] = datetime.now(timezone.utc).isoformat()
            write_json_atomic(out_path, result)
            print(f"[SAVED] mode={mode_name} N={n:,} -> {out_path}")


if __name__ == "__main__":
    main()