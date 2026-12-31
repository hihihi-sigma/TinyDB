#!/usr/bin/env python3
import argparse
import csv
import json
import os
import subprocess
from datetime import datetime, timezone
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import unquote

# Chạy cả 2 phần bằng 1 lệnh duy nhất:
#   python benchmark/run_bench.py --mode btree --label "ZeroCopy + Tx/OLTP"
# - Lượt 1: Chạy 14 metric cơ bản (Mục 1-5) qua 1e4..1e7 -> Tab 1 (Benchmark Cơ bản)
# - Lượt 2: Chạy Begin-Commit & Rollback (Mục 6+) qua 1e4..1e6 -> Tab 2 (Begin-Commit & Rollback)

BENCH_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT_DIR = os.path.abspath(os.path.join(BENCH_DIR, ".."))
INC_DIR = os.path.join(ROOT_DIR, "include")
BUILD_DIR = os.path.join(ROOT_DIR, "build")

SCALES = [10_000, 100_000, 1_000_000, 10_000_000]
SYNC_SCALES = [10_000, 100_000, 1_000_000, 10_000_000]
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


def run_one_scale(
    bin_path: str,
    mode_fallback: str,
    n: int,
    k: int,
    csv_path: str,
    run_mode: int = 2,
    wal_sync: str = "0",
) -> tuple[str, dict[str, dict]]:
    part_tag = {0: "Core+BCR", 1: "BCR", 2: "Core"}.get(run_mode, "Core")
    print(f"[RUN] {os.path.basename(bin_path)} | {part_tag} | N={n:,} | K={k:,}")
    env = os.environ.copy()
    env["TINYDB_WAL_SYNC"] = wal_sync
    cmd = [bin_path, str(n), str(k), csv_path]
    if mode_fallback == "btree":
        cmd.append(str(run_mode))

    subprocess.run(cmd, cwd=ROOT_DIR, env=env, check=True)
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
        if isinstance(raw, dict) and isinstance(raw.get("data"), dict):
            return {
                "updated_at": raw.get("updated_at", now_iso),
                "scales": raw.get("scales", [str(s) for s in scales]),
                "runs": [
                    {
                        "id": "run_1",
                        "label": "Run 1 (Previous)",
                        "bench_type": "core",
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
        if rid.startswith("run_"):
            num_part = rid[4:].split("_")[0]
            if num_part.isdigit():
                max_num = max(max_num, int(num_part))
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

        def do_DELETE(self):
            if self.path.startswith("/api/runs/"):
                run_id = unquote(self.path[len("/api/runs/"):].split("?")[0])
                payload = load_or_migrate_json(json_path, SCALES)
                before = len(payload["runs"])
                payload["runs"] = [r for r in payload["runs"] if r.get("id") != run_id]
                if len(payload["runs"]) < before:
                    payload["updated_at"] = datetime.now(timezone.utc).isoformat()
                    write_json_atomic(json_path, payload)
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.end_headers()
                    self.wfile.write(json.dumps({"ok": True, "deleted": run_id}).encode())
                    return
                self.send_response(404)
                self.end_headers()
                return
            self.send_response(404)
            self.end_headers()

    print(f"[SERVE] Mở trình duyệt tại: http://localhost:{port}/bench.html")
    ThreadingHTTPServer(("127.0.0.1", port), BenchHandler).serve_forever()


def print_tx_summary(tx_run: dict | None) -> None:
    if not tx_run:
        return
    tx_metrics = ("tx_batch_insert", "tx_oltp_mixed", "rollback_in_ram", "rollback_wal_spill")
    print("\n================ TỔNG HỢP PHẦN 2: BEGIN-COMMIT & ROLLBACK ================")
    for scale_str in sorted(tx_run.get("data", {}).keys(), key=lambda x: int(x)):
        b1 = tx_run["data"].get(scale_str, {}).get("btree", {})
        if not any(m in b1 for m in tx_metrics):
            continue
        print(f"Scale N = {int(scale_str):,}:")
        for m in tx_metrics:
            if m not in b1:
                continue
            ms1 = b1[m]["total_ms"]
            us1 = b1[m]["avg_us_per_op"]
            print(f"  - {m:<20}: {ms1:8.2f} ms ({us1:8.2f} us/op)")
    print("===========================================================================\n")


def main() -> None:
    os.makedirs(BUILD_DIR, exist_ok=True)
    default_out = os.path.join(BENCH_DIR, "btree_linear_results.json")

    parser = argparse.ArgumentParser(description="Chạy benchmark 2 phần (Phần 1 Cơ bản + Phần 2 Begin-Commit-Rollback)")
    parser.add_argument("--mode", choices=["btree", "linear", "all"])
    parser.add_argument("--scales", nargs="+", type=int, default=SCALES)
    parser.add_argument("--sync-scales", nargs="+", type=int, default=SYNC_SCALES,
                        help="Các mốc chạy Phần 2 Begin-Commit-Rollback (mặc định: 10000 100000 1000000)")
    parser.add_argument("--no-sync-pass", action="store_true",
                        help="Bỏ qua lượt chạy Phần 2 (Begin-Commit-Rollback)")
    parser.add_argument("--k", type=int, default=500)
    parser.add_argument("--k-1e7", type=int, default=500)
    parser.add_argument("--label", default="", help="Tên gợi nhớ cho lần chạy này (vd: 'ZeroCopy + Tx')")
    parser.add_argument("--run-id", default="", help="Ghi tiếp vào run_id có sẵn thay vì tạo run mới")
    parser.add_argument("--serve", action="store_true", help="Mở web server cho bench.html")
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
    modes = ["btree", "linear"] if args.mode == "all" else [args.mode]
    run_tx_pass = ("btree" in modes) and (not args.no_sync_pass) and len(args.sync_scales) > 0

    target_run = None
    if args.run_id:
        for r in result["runs"]:
            if r.get("id") == args.run_id:
                target_run = r
                break

    base_label = args.label.strip()
    if target_run is None:
        num = next_run_number(result["runs"])
        rid = args.run_id or f"run_{num}"
        label_main = base_label if base_label else f"Run {num}"
        target_run = {
            "id": rid,
            "label": label_main,
            "bench_type": "core",
            "created_at": datetime.now(timezone.utc).isoformat(),
            "data": {},
        }
        result["runs"].append(target_run)

    ext = ".exe" if os.name == "nt" else ""
    btree_bin_path = ""

    # LƯỢT 1: Chạy Phần 1 (14 metric cơ bản) với TINYDB_WAL_SYNC=0 -> Tab 1 trên bench.html
    for m in modes:
        bench_src = os.path.join("benchmark", f"bench_{m}.c")
        bin_path = os.path.join(BUILD_DIR, f"bench_{m}{ext}")
        build_bin(args.cc, args.cflags, bench_src, args.engine_srcs, bin_path)
        if m == "btree":
            btree_bin_path = bin_path

        for n in args.scales:
            k_eff = args.k_1e7 if n >= 10_000_000 else args.k
            tmp_csv = os.path.join(BUILD_DIR, f"_tmp_{m}_{n}.csv")
            mode_name, metrics = run_one_scale(bin_path, m, n, k_eff, tmp_csv, run_mode=2, wal_sync="0")
            target_run["data"].setdefault(str(n), {})[mode_name] = metrics
            result["updated_at"] = datetime.now(timezone.utc).isoformat()
            write_json_atomic(out_path, result)
            print(f"[SAVED] {target_run['id']} ({target_run['label']}) | mode={mode_name} N={n:,}")

    # LƯỢT 2: Chạy Phần 2 (Begin-Commit & Rollback) với TINYDB_WAL_SYNC=1 -> Tab 2 trên bench.html
    tx_run = None
    if run_tx_pass and btree_bin_path:
        num2 = next_run_number(result["runs"])
        rid2 = f"{target_run['id']}_tx" if args.run_id else f"run_{num2}"
        label2 = base_label if base_label else f"Run {num2}"
        tx_run = {
            "id": rid2,
            "label": label2,
            "bench_type": "tx",
            "created_at": datetime.now(timezone.utc).isoformat(),
            "data": {},
        }
        result["runs"].append(tx_run)

        for n in args.sync_scales:
            k_eff = args.k_1e7 if n >= 10_000_000 else args.k
            tmp_csv = os.path.join(BUILD_DIR, f"_tmp_btree_tx_{n}.csv")
            mode_name, metrics = run_one_scale(btree_bin_path, "btree", n, k_eff, tmp_csv, run_mode=1, wal_sync="1")
            tx_run["data"].setdefault(str(n), {})[mode_name] = metrics
            result["updated_at"] = datetime.now(timezone.utc).isoformat()
            write_json_atomic(out_path, result)
            print(f"[SAVED] {tx_run['id']} ({tx_run['label']}) | mode={mode_name} N={n:,}")

    if "btree" in modes:
        print_tx_summary(tx_run)


if __name__ == "__main__":
    main()