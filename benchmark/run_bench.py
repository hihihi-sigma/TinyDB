#!/usr/bin/env python3
import argparse
import csv
import json
import os
import subprocess
import sys
from datetime import datetime, timezone
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import unquote

# python benchmark/run_bench.py --mode btree --label ""

BENCH_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT_DIR = os.path.abspath(os.path.join(BENCH_DIR, ".."))
INC_DIR = os.path.join(ROOT_DIR, "include")
BUILD_DIR = os.path.join(ROOT_DIR, "build")

SCALES = [10_000, 100_000, 1_000_000, 10_000_000]
ENGINE_SRCS = [
    "src/table.c",
    "src/btree.c",
    "src/pager.c",
    "src/wal.c",
    "src/where.c",
    "src/parser.c",
    "src/execute.c",
    "src/input_buffer.c",
]


def resolve_root_path(path: str) -> str:
    return path if os.path.isabs(path) else os.path.normpath(os.path.join(ROOT_DIR, path))


def build_bin(cc: str, cflags: list[str], bench_src: str, engine_srcs: list[str], out_bin: str) -> None:
    resolved_bench = resolve_root_path(bench_src)
    if not os.path.exists(resolved_bench):
        raise FileNotFoundError(f"Missing benchmark source: {resolved_bench}")
    srcs = [resolved_bench] + [resolve_root_path(s) for s in engine_srcs if os.path.exists(resolve_root_path(s))]
    effective_cflags = list(cflags)
    if f"-I{INC_DIR}" not in effective_cflags and "-Iinclude" not in effective_cflags:
        effective_cflags.append(f"-I{INC_DIR}")
    cmd = [cc, *effective_cflags, *srcs, "-o", out_bin]
    if os.name == "nt" and "-lpsapi" not in cmd:
        cmd.append("-lpsapi")
    os.makedirs(os.path.dirname(os.path.abspath(out_bin)), exist_ok=True)
    print("[BUILD]", " ".join(cmd))
    subprocess.run(cmd, cwd=ROOT_DIR, check=True)


def _to_int(val: str | None) -> int | None:
    return None if (val is None or val == "") else int(float(val))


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
            ops = int(float(row.get("ops") or row.get("k_ops") or "0"))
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
        ins, fl = metrics["insert"], metrics["close_flush"]
        ops = ins["k_ops"] or fl["k_ops"] or n
        total_ms = ins["total_ms"] + fl["total_ms"]
        avg_ns = (total_ms * 1e6 / ops) if ops > 0 else 0.0
        metrics["insert_total"] = {
            "n_rows": n, "k_ops": ops, "total_ms": total_ms,
            "avg_ns_per_op": avg_ns, "avg_us_per_op": round(avg_ns / 1000.0, 4),
        }
    if os.path.exists(csv_path):
        os.remove(csv_path)
    return mode_name, metrics


def load_or_migrate_json(path: str, scales: list[int]) -> dict:
    now_iso = datetime.now(timezone.utc).isoformat()
    if os.path.exists(path):
        with open(path, "r", encoding="utf-8") as f:
            raw = json.load(f)
        if isinstance(raw, dict) and isinstance(raw.get("runs"), list):
            return raw
        # Tự động chuyển định dạng cũ (1 lần chạy) thành Run 1
        if isinstance(raw, dict) and isinstance(raw.get("data"), dict):
            return {
                "updated_at": raw.get("updated_at", now_iso),
                "scales": raw.get("scales", [str(s) for s in scales]),
                "runs": [
                    {
                        "id": "run_1",
                        "label": "Run 1 (Previous)",
                        "created_at": raw.get("updated_at", now_iso),
                        "data": raw["data"],
                    }
                ],
            }
    return {"updated_at": now_iso, "scales": [str(s) for s in scales], "runs": []}


def write_json_atomic(path: str, payload: dict) -> None:
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    tmp_path = path + ".tmp"
    with open(tmp_path, "w", encoding="utf-8") as f:
        json.dump(payload, f, indent=2)
    os.replace(tmp_path, path)


def next_run_number(runs: list[dict]) -> int:
    max_num = 0
    for r in runs:
        rid = str(r.get("id", ""))
        if rid.startswith("run_") and rid[4:].isdigit():
            max_num = max(max_num, int(rid[4:]))
    return max_num + 1


def serve_dashboard(json_path: str, port: int) -> None:
    class BenchHandler(SimpleHTTPRequestHandler):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, directory=BENCH_DIR, **kwargs)

        def do_PATCH(self):
            if self.path.startswith("/api/runs/"):
                run_id = unquote(self.path[len("/api/runs/"):].split("?")[0])
                length = int(self.headers.get("Content-Length", 0))
                body = json.loads(self.rfile.read(length).decode("utf-8")) if length > 0 else {}
                new_label = str(body.get("label", "")).strip()
                if not new_label:
                    self.send_response(400)
                    self.end_headers()
                    return
                payload = load_or_migrate_json(json_path, SCALES)
                updated = False
                for r in payload["runs"]:
                    if r.get("id") == run_id:
                        r["label"] = new_label
                        updated = True
                        break
                if updated:
                    payload["updated_at"] = datetime.now(timezone.utc).isoformat()
                    write_json_atomic(json_path, payload)
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.end_headers()
                    self.wfile.write(json.dumps({"ok": True, "id": run_id, "label": new_label}).encode())
                    return
                self.send_response(404)
                self.end_headers()
                return
            self.send_response(404)
            self.end_headers()

    print(f"[SERVE] Mở trình duyệt tại: http://localhost:{port}/bench.html")
    ThreadingHTTPServer(("127.0.0.1", port), BenchHandler).serve_forever()


def main() -> None:
    os.makedirs(BUILD_DIR, exist_ok=True)
    default_out = os.path.join(BENCH_DIR, "btree_linear_results.json")

    parser = argparse.ArgumentParser(description="Chạy benchmark nhiều lần và lưu lịch sử")
    parser.add_argument("--mode", choices=["btree", "linear", "all"])
    parser.add_argument("--scales", nargs="+", type=int, default=SCALES)
    parser.add_argument("--k", type=int, default=500)
    parser.add_argument("--k-1e7", type=int, default=500)
    parser.add_argument("--label", default="", help="Tên gợi nhớ cho lần chạy này (vd: 'Buffer Pool + Random')")
    parser.add_argument("--run-id", default="", help="Ghi tiếp vào run_id có sẵn thay vì tạo run mới")
    parser.add_argument("--serve", action="store_true", help="Mở web server cho bench.html (hỗ trợ nút Xóa Run)")
    parser.add_argument("--port", type=int, default=8000)
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--cflags", nargs="*", default=["-O2", "-Wall", "-Wextra", f"-I{INC_DIR}", "-DTINYDB_STATS"])
    parser.add_argument("--engine-srcs", nargs="*", default=ENGINE_SRCS)
    parser.add_argument("--out", default=default_out)
    args = parser.parse_args()

    out_path = resolve_root_path(args.out)

    if args.serve:
        serve_dashboard(out_path, args.port)
        return

    if not args.mode:
        parser.error("Cần truyền --mode (btree|linear|all) hoặc --serve")

    result = load_or_migrate_json(out_path, args.scales)
    target_run = None
    if args.run_id:
        for r in result["runs"]:
            if r.get("id") == args.run_id:
                target_run = r
                break

    if target_run is None:
        num = next_run_number(result["runs"])
        rid = args.run_id or f"run_{num}"
        label = args.label.strip() or f"Run {num}"
        target_run = {
            "id": rid,
            "label": label,
            "created_at": datetime.now(timezone.utc).isoformat(),
            "data": {},
        }
        result["runs"].append(target_run)

    modes = ["btree", "linear"] if args.mode == "all" else [args.mode]
    ext = ".exe" if os.name == "nt" else ""

    for m in modes:
        bench_src = os.path.join("benchmark", f"bench_{m}.c")
        bin_path = os.path.join(BUILD_DIR, f"bench_{m}{ext}")
        build_bin(args.cc, args.cflags, bench_src, args.engine_srcs, bin_path)

        for n in args.scales:
            k_eff = args.k_1e7 if n >= 10_000_000 else args.k
            tmp_csv = os.path.join(BUILD_DIR, f"_tmp_{m}_{n}.csv")
            mode_name, metrics = run_one_scale(bin_path, m, n, k_eff, tmp_csv)
            target_run["data"].setdefault(str(n), {})[mode_name] = metrics
            result["updated_at"] = datetime.now(timezone.utc).isoformat()
            write_json_atomic(out_path, result)
            print(f"[SAVED] {target_run['id']} ({target_run['label']}) | mode={mode_name} N={n:,}")


if __name__ == "__main__":
    main()