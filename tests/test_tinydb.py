import subprocess
import random
import time
import os
import sys

# Tự động lấy đường dẫn thư mục gốc dự án (thư mục cha của tests/)
TEST_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT_DIR = os.path.abspath(os.path.join(TEST_DIR, ".."))

# Trỏ đúng tới ct.exe (hoặc ct) ở thư mục gốc
EXE_NAME = "ct.exe" if os.name == "nt" else "ct"
BIN = os.path.join(ROOT_DIR, EXE_NAME)
DB_FILE = os.path.join(ROOT_DIR, "test.db")


def run_session(commands, pool_frames=16):
    env = os.environ.copy()
    env["TINYDB_POOL_FRAMES"] = str(pool_frames)
    payload = "\n".join(commands) + "\n.exit\n"
    t0 = time.perf_counter()
    proc = subprocess.run(
        [BIN],
        input=payload,
        text=True,
        capture_output=True,
        env=env,
        cwd=ROOT_DIR,
        timeout=60,
    )
    elapsed_ms = (time.perf_counter() - t0) * 1000.0
    return proc.returncode, proc.stdout, proc.stderr, elapsed_ms


def clean_db():
    if os.path.exists(DB_FILE):
        os.remove(DB_FILE)


def assert_no_errors(rc, stderr, step_name):
    assert rc == 0, f"[{step_name}] Non-zero exit code: {rc}\nSTDERR:\n{stderr}"
    assert "[PIN LEAK]" not in stderr, f"[{step_name}] PIN LEAK detected!\n{stderr}"
    assert "FATAL" not in stderr, f"[{step_name}] FATAL error!\n{stderr}"
    assert "ERROR" not in stderr and "ERR" not in stderr, f"[{step_name}] LOG_ERR triggered!\n{stderr}"


def extract_data_lines(stdout):
    lines = []
    for raw in stdout.splitlines():
        cleaned = raw.replace("Tinydb>", "").strip()
        if cleaned and cleaned != "Executed Successfully":
            lines.append(cleaned)
    return lines


def test_1_crud_and_persistence():
    clean_db()
    cmds = [
        "INSERT 1 alice alice@example.com",
        "INSERT 2 bob bob@example.com",
        "INSERT 1 dup dup@example.com",  # phải báo Duplicated ID
        "UPDATE alice_new alice2@example.com WHERE id = 1",
        "DEL WHERE id = 2",
    ]
    rc, out, err, _ = run_session(cmds, pool_frames=16)
    assert_no_errors(rc, err, "Test 1 - Write")
    assert "Duplicated ID" in out, "Expected Duplicated ID"

    # Mở lại DB ở phiên mới để kiểm tra lưu đĩa (persistence)
    rc, out, err, _ = run_session(["SELECT *"], pool_frames=16)
    assert_no_errors(rc, err, "Test 1 - Persistence")
    lines = extract_data_lines(out)
    assert lines == ["1 alice_new alice2@example.com"], f"Unexpected rows: {lines}"
    print("[PASS] Test 1: CRUD & Persistence")


def test_2_sequential_vs_random_benchmark(n=3000):
    # --- A. Sequential Insert & Lookup ---
    clean_db()
    seq_ids = list(range(1, n + 1))
    ins_cmds = [f"INSERT {i} user{i} u{i}@mail.com" for i in seq_ids]
    rc, _, err, t_seq_ins = run_session(ins_cmds, pool_frames=16)
    assert_no_errors(rc, err, "Test 2A - Seq Insert")

    sel_cmds = [f"SELECT WHERE id = {i}" for i in seq_ids]
    rc, _, err, t_seq_sel = run_session(sel_cmds, pool_frames=16)
    assert_no_errors(rc, err, "Test 2A - Seq Select")

    # --- B. Random Insert, Lookup, Update & Delete ---
    clean_db()
    rng = random.Random(42)
    rand_ids = list(range(1, n + 1))
    rng.shuffle(rand_ids)

    ins_rand = [f"INSERT {i} user{i} u{i}@mail.com" for i in rand_ids]
    rc, _, err, t_rnd_ins = run_session(ins_rand, pool_frames=16)
    assert_no_errors(rc, err, "Test 2B - Random Insert")

    rng.shuffle(rand_ids)
    sel_rand = [f"SELECT WHERE id = {i}" for i in rand_ids]
    rc, out, err, t_rnd_sel = run_session(sel_rand, pool_frames=16)
    assert_no_errors(rc, err, "Test 2B - Random Select")
    assert "Index Not Found" not in out, "Some random keys were lost after splits!"

    # Random Update 250 keys & Random Delete 250 keys
    targets = rand_ids[:500]
    mut_cmds = [f"UPDATE mod{i} m{i}@mail.com WHERE id = {i}" for i in targets[:250]]
    mut_cmds += [f"DEL WHERE id = {i}" for i in targets[250:]]
    rc, out, err, t_rnd_mut = run_session(mut_cmds, pool_frames=16)
    assert_no_errors(rc, err, "Test 2B - Random Update/Delete")
    assert "Index Not Found" not in out, "Random update/delete missed existing key!"

    # Kiểm tra thứ tự tăng dần toàn cây sau hàng loạt split & delete ngẫu nhiên
    rc, out, err, _ = run_session(["SELECT *"], pool_frames=16)
    assert_no_errors(rc, err, "Test 2B - Full Scan Order Check")
    returned_ids = []
    for line in extract_data_lines(out):
        parts = line.split()
        if len(parts) == 3 and parts[0].isdigit():
            returned_ids.append(int(parts[0]))
    assert len(returned_ids) == n - 250, f"Expected {n - 250} rows, got {len(returned_ids)}"
    assert returned_ids == sorted(returned_ids), "B+Tree leaf order corrupted!"

    print(f"[PASS] Test 2 (N={n}, TINYDB_POOL_FRAMES=16):")
    print(f"       Sequential : INSERT = {t_seq_ins:7.1f} ms | POINT SELECT = {t_seq_sel:7.1f} ms")
    print(f"       Random     : INSERT = {t_rnd_ins:7.1f} ms | POINT SELECT = {t_rnd_sel:7.1f} ms | MUTATE(500) = {t_rnd_mut:7.1f} ms")


def test_3_where_edge_cases():
    cmds = [
        "SELECT WHERE id >= 100 AND id <= 110",
        "SELECT WHERE id >= 500 AND id <= 100",  # khoảng rỗng -> Index Not Found
        "SELECT WHERE (id < 5 OR id > 2995) AND username != nobody",
        "SELECT WHERE (id = 1",                   # lỗi cú pháp thiếu ngoặc
        "INSERT -5 bad bad@mail.com",
        "SELECT WHERE id = 999999999999999",
    ]
    rc, out, err, _ = run_session(cmds, pool_frames=16)
    assert_no_errors(rc, err, "Test 3 - Edge Cases")
    assert "Syntax Error" in out
    assert "Index Not Found" in out
    print("[PASS] Test 3: Range Queries & Malformed Input Fuzzing")


if __name__ == "__main__":
    if not os.path.exists(BIN):
        print(f"Binary {BIN} not found. Build it first using Makefile.")
        sys.exit(1)
    test_1_crud_and_persistence()
    test_2_sequential_vs_random_benchmark(n=3000)
    test_3_where_edge_cases()
    clean_db()
    print("\nALL TESTS PASSED!")