import argparse
import os
import subprocess
import time

BIN = "./ct"
N_DEFAULT = 10_000_000
K_DEFAULT = 10_000_000

# python bench.py insert
# python bench.py select
# python bench.py update
# python bench.py delete
# python bench.py all

def run_batch(commands: list[str], db_path: str) -> float:
    payload = "\n".join(commands) + "\n.exit\n"
    t0 = time.perf_counter()
    proc = subprocess.run(
        [BIN, db_path],
        input=payload,
        text=True,
        capture_output=True,
    )
    t1 = time.perf_counter()
    if proc.returncode != 0:
        print(f"Lỗi khi chạy binary (returncode={proc.returncode})")
        print("STDERR:", proc.stderr)
        raise SystemExit(1)
    return t1 - t0


def reset_db(db_path: str) -> None:
    if os.path.exists(db_path):
        os.remove(db_path)


def seed_db(db_path: str, n: int) -> None:
    reset_db(db_path)
    cmds = [f"insert {i} user{i} user{i}@mail.com" for i in range(1, n + 1)]
    run_batch(cmds, db_path)


def bench_insert(n: int, db_path: str) -> None:
    reset_db(db_path)
    cmds = [f"insert {i} user{i} user{i}@mail.com" for i in range(1, n + 1)]
    total_s = run_batch(cmds, db_path)
    print(f"[INSERT] N={n} | Tổng: {total_s * 1e3:.2f} ms | TB: {(total_s / n) * 1e6:.2f} us/row")


def bench_select(n: int, k: int, db_path: str) -> None:
    seed_db(db_path, n)
    cmds = [f"select where id = {n - (i % 100)}" for i in range(k)]
    total_s = run_batch(cmds, db_path)
    print(f"[SELECT] N={n}, K={k} | Tổng: {total_s * 1e3:.2f} ms | TB: {(total_s / k) * 1e3:.4f} ms/query")


def bench_update(n: int, k: int, db_path: str) -> None:
    seed_db(db_path, n)
    cmds = [f"update upd_u{i} upd_{i}@mail.com where id = {n - (i % 100)}" for i in range(k)]
    total_s = run_batch(cmds, db_path)
    print(f"[UPDATE] N={n}, K={k} | Tổng: {total_s * 1e3:.2f} ms | TB: {(total_s / k) * 1e3:.4f} ms/query")


def bench_delete(n: int, k: int, db_path: str) -> None:
    seed_db(db_path, n)
    cmds = [f"del where id = {n - i}" for i in range(k)]
    total_s = run_batch(cmds, db_path)
    print(f"[DELETE] N={n}, K={k} | Tổng: {total_s * 1e3:.2f} ms | TB: {(total_s / k) * 1e3:.4f} ms/query")


def main() -> None:
    parser = argparse.ArgumentParser(description="Benchmark TinyDB")
    parser.add_argument("mode", choices=["insert", "select", "update", "delete", "all"])
    parser.add_argument("-n", type=int, default=N_DEFAULT, help="Số dòng nạp ban đầu")
    parser.add_argument("-k", type=int, default=K_DEFAULT, help="Số query đo cho select/update/delete")
    args = parser.parse_args()

    if args.mode in ("insert", "all"):
        bench_insert(args.n, f"db_insert_{args.n}.db")
    if args.mode in ("select", "all"):
        bench_select(args.n, args.k, f"db_select_{args.n}.db")
    if args.mode in ("update", "all"):
        bench_update(args.n, args.k, f"db_update_{args.n}.db")
    if args.mode in ("delete", "all"):
        bench_delete(args.n, args.k, f"db_delete_{args.n}.db")


if __name__ == "__main__":
    main()