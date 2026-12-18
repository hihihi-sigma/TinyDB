# TinyDB

A small SQL-like database engine written from scratch in **C**. It has an interactive REPL, a page-based storage engine with on-disk persistence, a recursive-descent `WHERE` parser (`AND` / `OR` / parentheses), and a **B+Tree** primary-key index. The engine was benchmarked against a linear full-scan baseline at **10⁴, 10⁵, 10⁶ and 10⁷ rows**.

> **Headline result:** at 10,000,000 rows, an `id = x` lookup takes **~3.2 µs** on the B+Tree versus **~249 ms** for a linear scan (**~77,000× faster**). `UPDATE` and `DELETE` by id are up to **~733,000× faster**. The price is slower inserts (~13 µs/op vs. ~0.3–0.5 µs/op for an append-only scan layout).

---

## Table of contents

1. [Features](#features)
2. [Project layout](#project-layout)
3. [Build and run](#build-and-run)
4. [SQL syntax](#sql-syntax)
5. [Architecture](#architecture)
6. [Development history](#development-history)
7. [Bugs found and fixed](#bugs-found-and-fixed)
8. [Query optimizations](#query-optimizations)
9. [Benchmarks](#benchmarks)
10. [Known limitations](#known-limitations)
11. [Future work](#future-work)

---

## Features

- Interactive REPL (`Tinydb>` prompt) with meta-commands (`.exit`, …).
- `INSERT`, `SELECT`, `UPDATE`, `DEL` (full CRUD).
- `WHERE` clauses with comparison operators on `id`, `username`, `email`, combined with `AND` / `OR` and parentheses, parsed into an AST by a recursive-descent parser.
- Persistent storage in a single `.db` file through a pager (4 KB pages).
- **B+Tree** index on the primary key `id`: leaf nodes are chained with `next_leaf` for ordered range scans, internal nodes support multi-level splits.
- Index-aware execution paths for `=`, `>`, `>=`, `<`, `<=` and `lo <= id <= hi` in `SELECT`, `UPDATE` and `DEL`.
- Benchmark suite (C harness + Python runner + HTML dashboard) covering 10⁴ → 10⁷ rows.

## Project layout

```
tinydb/
├── include/                # headers
│   ├── input_buffer.h
│   ├── parserr.h           # statement parsing
│   ├── table.h             # Row, Table, ExecuteResult, table_* API
│   ├── pager.h             # PAGE_SIZE, TABLE_MAX_PAGES, Pager
│   ├── btree.h             # node layout constants + accessors
│   ├── cursor.h
│   └── where.h             # WhereClause AST, tokenizer, parser
├── src/
│   ├── main.c              # REPL loop
│   ├── input_buffer.c
│   ├── parser.c            # prepare_statement, meta-commands
│   ├── where.c             # tokenizer, parse_or/and/primary/condition, eval_where
│   ├── execute.c           # statement dispatch
│   ├── table.c             # db_open/db_close, table_*_at (select/update/delete)
│   ├── pager.c             # page cache, file I/O
│   └── btree.c             # B+Tree: find, insert, leaf/internal split, create_new_root
├── bench_btree.c           # benchmark: B+Tree execution paths
├── bench_linear.c          # benchmark: linear full-scan baseline
├── run_bench.py            # builds + runs benchmarks, writes btree_linear_results.json
├── btree_linear_1e4_1e7.html   # dashboard (tables + charts)
├── btree_linear_results.json
└── Makefile
```

> Exact file names may differ slightly in your tree; the responsibilities above are what matters.

## Build and run

Developed on Windows with **MSYS2 UCRT64** (gcc, make, gdb). It also builds on Linux/macOS with minor changes (see the note on 64-bit seeking below).

```bash
make            # build into build/ and link the executable
make run        # build + start the REPL
make clean
make rebuild
```

The executable name is set by `TARGET` in the `Makefile` (currently `ct`):

```bash
./ct test.db    # open (or create) a database file
```

Compiler flags: `-Wall -Wextra -std=c11 -g -Iinclude` (use `-O2` for benchmarks).

## SQL syntax

```text
insert <id> <username> <email>
select *
select where <condition>
update <username> <email> where <condition>
del where <condition>
.exit
```

- `username` and `email` must be single tokens without spaces (enforced; `insert 4 ss cc bb w` is rejected as a syntax error).
- `<condition>` supports `=`, `!=`, `<`, `<=`, `>`, `>=` on `id`, `username`, `email`; combine with `and` / `or` and parentheses.

Examples:

```text
Tinydb> insert 1 alice alice@mail.com
Tinydb> select where id >= 2 and id < 100
Tinydb> select where id <= 100 or id > 2
Tinydb> update newname new@mail.com where id = 3
Tinydb> del where id = 3
Tinydb> .exit
```

## Architecture

```
          ┌────────────┐   Statement   ┌────────────┐
 stdin ─▶ │ main / REPL│ ────────────▶ │  parser    │
          └────────────┘               │ + where.c  │  WhereClause (AST)
                                       └─────┬──────┘
                                             ▼
                                       ┌────────────┐
                                       │  execute   │
                                       └─────┬──────┘
                                             ▼
                                ┌──────────────────────────┐
                                │ table.c  (table_*_at)    │  index-aware paths
                                └─────┬──────────────┬─────┘
                                      ▼              ▼
                                ┌──────────┐   ┌──────────┐
                                │ btree.c  │   │ cursor   │
                                └─────┬────┘   └──────────┘
                                      ▼
                                ┌──────────┐
                                │ pager.c  │ ── 4 KB pages ──▶ file.db
                                └──────────┘
```
### Module dependencies

![TinyDB module dependencies](docs/module-dependencies.svg)

Arrows point from the module that provides something to the module that uses it.

### Row format

| Field      | Size      | Offset |
|------------|-----------|--------|
| `id`       | 4 bytes   | 0      |
| `username` | 64 bytes  | 4      |
| `email`    | 128 bytes | 68     |
| **Row**    | **196 bytes** |    |

Rows are serialized with `memcpy` into fixed offsets inside a page cell.

### Pager

- `PAGE_SIZE = 4096`.
- Pages are loaded lazily (`pager_get_pages`) into a pointer array and written back on close (`pager_flush`).
- `get_unused_page_num` hands out the next free page for node splits.
- `TABLE_MAX_PAGES` was raised from 524,288 to 2,097,152 so 10⁷ rows fit (see bugs below).

### B+Tree node layout

Common header (6 bytes): node type (1), is_root (1), parent pointer (4).

| Node     | Header | Body                                   | Capacity |
|----------|--------|----------------------------------------|----------|
| Leaf     | 14 B (common + `num_cells` + `next_leaf`) | cells of 196 B (key = first 4 B of row, value = row) | `(4096 − 14) / 196 = ` **20 cells** |
| Internal | 14 B (common + `num_keys` + `right_child`) | cells of 8 B (child pointer + key) | `(4096 − 14) / 8 = ` **510 keys** (511 children) |

- **Leaf split:** a full leaf (20 cells) plus one new cell = 21 cells → **11 left / 10 right**.
- **Internal split:** gathers the existing children + the new one, redistributes them across the old and a new node, updates parent pointers and the parent key, and creates a new root if the root splits.
- Leaves are linked via `next_leaf`, so range scans walk leaves without going back up the tree.
- With sequential inserts, leaves end up ~50% full (≈10–11 rows each). At 10⁷ rows that is about 1M leaf pages (~4 GB), yet the tree is only ~3–4 levels deep thanks to a fan-out of up to 511.

## Development history

1. **Foundations** – Split the single-file prototype into `input_buffer`, `parser`, `table`, `main`; in-memory array of rows with `INSERT`, `SELECT`, `DEL`. Added a `Makefile` with `src/`, `include/`, `build/` layout.
2. **UPDATE** – Added `UPDATE` first with the simple `update <id> <user> <email>` form.
3. **WHERE clause** – Introduced `WhereClause`, then replaced the ad-hoc version with a real **tokenizer + recursive-descent parser** (`parse_or → parse_and → parse_primary → parse_condition`), producing an AST evaluated by `eval_where(where, row)`. Added `AND`, `OR`, parentheses; `strtoul` + `errno`/`ERANGE` range checks for ids; username/email validation (no spaces).
4. **Persistence** – Replaced the in-memory array with a **pager** and a `.db` file; rows are serialized at fixed offsets; `db_open` / `db_close`; `DEL` persists via `ftruncate`.
5. **Benchmark of the linear design** – Measured the flat design to decide whether a B+Tree was worth it, which required raising `TABLE_MAX_ROWS` / `MAX_PAGES` (originally 1,024 rows and 100 pages).
6. **B+Tree** – Implemented node accessors, `leaf_node_find`, `internal_node_find`, leaf split, internal split, `create_new_root`, `table_start`, `print_tree`, and rewrote `table_*` on top of cursors.
7. **Index-aware execution** – Added fast paths in `table_select_at`, `table_update_at`, `table_delete_at` for `=`, `>=/>`, `<=/<` and `AND` ranges on `id`.
8. **Benchmarking at scale** – Wrote C benchmarks for B+Tree and linear modes, a Python runner that saves results after each scale, and an HTML dashboard; ran 10⁴ → 10⁷ rows and fixed the scale-related bugs (page limit, 32-bit file offsets).

## Bugs found and fixed

### Build and architecture

| Problem | Cause | Fix |
|---|---|---|
| `execute_statement` not linking from `main.c` | declared `static` in `table.c` | removed `static`, added a prototype in a header |
| `unknown type name 'Row'` | **circular include**: `parserr.h` needs `Row` (from `table.h`) while `table.h` needs `Statement` (from `parserr.h`) | made dependencies one-directional; moved execution into its own file; later used forward declarations (`typedef struct Cursor Cursor;`) to break `btree.h` ↔ `table.h` cycles |
| Implicit declaration / missing symbols | headers not included in each `.c` (`stdlib.h`, `string.h`, `ctype.h`, …) | each `.c` includes what it uses; VS Code IntelliSense ≠ real `gcc -Wall -Wextra` |
| `undefined reference to pager_get_pages` | linking only `btree.o` | link all objects via the Makefile |
| Stale-looking build errors | unsaved files / old `.o` | save + `make rebuild` |

### Pointers and memory

- **`WhereClause` embedded vs. pointer:** moving `WhereClause` out of `Statement` into heap-allocated trees needed consistent ownership. Switching to pointer-to-pointer (`WhereClause **out`) with `calloc` and a recursive `free_where` fixed an `UPDATE`-only crash (`SIGSEGV` on `.exit` found with `gdb`).
- `*where = *parsed` vs. `where = parsed`: assigning a local pointer only changes the callee's copy; the caller needs the struct contents or a `**` parameter.
- Added `free_where` calls after each statement to avoid leaks once the AST was heap-allocated.
- `exit()` inside `do_meta_command` skipped `db_close`; it now returns control so the table is flushed and freed.

### Persistence

- **Row count derived from file size was wrong.** `4096 / 196 = 20` rows per page leaves 176 bytes of padding; `file_length / ROW_SIZE` drifts upward every couple of pages (phantom rows). Fixed with
  `num_rows = (file_length / PAGE_SIZE) * ROWS_PER_PAGE + (file_length % PAGE_SIZE) / ROW_SIZE`.
- **Rows disappearing on reopen** (5 → 4 → 3 → 2 with `PAGE_SIZE = 512`): trailing partial page was flushed/truncated inconsistently. Fixed by flushing `BYTES_PER_PAGE` consistently and recomputing size with the correct formula; always delete the old `.db` when changing `PAGE_SIZE`.
- **Deleted rows came back after restart:** `DEL` only shrank RAM state. `db_close` now flushes the live pages and calls `ftruncate` to the new length.

### Parser and `WHERE`

- Rejected extra tokens: `insert 4 ss cc bb w` used to be accepted because `sscanf` stopped after three fields.
- Tokenizer treats `(` and `)` as separate tokens so `(id>=2)` and `( id >= 2 )` behave the same.
- **Operand order bug in `eval_where`:** `com_int(where->id, op, row->id)` compared `value <op> row` instead of `row <op> value`, so `id > 5` printed ids below 5. It only became visible after the B+Tree fallback path started using `eval_where` heavily. Fixed to `com_int(row->id, op, where->id)`; `com_str` now uses `strcmp(...) < 0 / > 0` instead of `== -1 / == 1`.

### B+Tree

- `internal_node_num_cells(...)` used without dereferencing (`*`) → address stored in a `uint32_t`.
- `leaf_node_find` stored the **key** in `cursor->cell_num` instead of the **index**.
- `get_node_max_key` for internal nodes must follow `right_child` recursively down to a leaf (not use the last cell); it now takes `Table *` to reach the pager. Also guards against `num_cells − 1` underflow on empty nodes.
- Internal split lost the **parent pointer** of the left node (grand-parent saved too late); `create_new_root` had to treat internal children specially (re-parent their children).
- **Crash at the 32nd sequential insert** (second leaf split): in `internal_node_insert`, the new cell was written at index `original_num_keys` *before* `num_cells` was incremented, so the safety guard in `internal_node_cell` called `exit(1)`. The error message was invisible because the benchmark had redirected `stdout` to `NUL`. Found with `gdb` (`break exit`, `bt`). Fix: save the old right child's max key, increment `num_cells`, then write the new cell/child.
- `SELECT … WHERE id >= x` printed only the first leaf: the cursor did not reset `cell_num = 0` when hopping to `next_leaf`, and `SELECT *` (`WHERE_NONE`) had no branch. Fixed by giving every operator its own explicit branch.

### Scale limits (found while running 10⁷ rows)

- `TABLE_MAX_PAGES = 524,288` is exhausted at ~5.7M rows (sequential inserts leave leaves ~half full, i.e. ≥ 1M pages for 10⁷ rows). Raised to **2,097,152**.
- `Error seeking before flush: Invalid argument` at the end of the 10⁷ run: on MinGW/UCRT64, `off_t` is 32-bit, so offsets above 2 GB overflow. Fixed by computing `int64_t offset = (int64_t)page_num * PAGE_SIZE` and using `_lseeki64` on Windows (`lseek` elsewhere). The same applies to `pager_open` (file length) and `pager_get_pages` (page reads).
- Benchmark harness: errors printed via `printf` vanished because `stdout` was redirected; benchmark diagnostics now go to `stderr`, with progress logging for long inserts.

## Query optimizations

Before the B+Tree, `DEL` shifted a flat array (O(N)). Options discussed: `memmove` shifting, swap-with-last, tombstones, and an index. The final design is the B+Tree with the following execution paths in `table_select_at`, `table_update_at` and `table_delete_at`:

| # | Condition on `id` | Strategy | Complexity |
|---|---|---|---|
| 1 | `id = x` | `table_find` → check one cell | O(log N) |
| 2 | `id >= x`, `id > x` | `table_find(x)`, then follow `next_leaf` to the end | O(log N + m) |
| 3 | `id <= x`, `id < x` | start at `table_start`, **stop as soon as `id` passes the bound** | O(m) |
| 4 | `lo <= id <= hi` (`AND`) | `table_find(lo)`, stop when `id > hi` | O(log N + m) |
| 5 | anything else (strings, `OR`, mixed) | full leaf-chain scan with `eval_where` | O(N) |

(*m* = number of rows touched.) `DELETE` removes cells in place with `memmove` inside a leaf and decrements `num_cells`.

**Benchmark design choices**

- Queries are built as ready-made `WhereClause` structs so the timings exclude tokenizing/parsing and measure only table/B+Tree work.
- `stdout` is redirected to `NUL` during timed loops so printing is not measured.
- Each metric runs on a fresh database file to avoid state leaking between tests.
- Monotonic high-resolution clock (`clock_gettime(CLOCK_MONOTONIC)`).

## Benchmarks

### Setup

- Machine: Windows, MSYS2 UCRT64, `gcc -O2`.
- Dataset: ids `1..N`, `username = user<i>`, `email = user<i>@mail.com`; row = 196 B; page = 4 KB.
- **K = 500 operations** for every read/update/delete metric at every scale; `insert` uses K = N (it inserts all N rows).
- Baseline "Linear" = full sequential scan of every row for each query (no index), measured with `bench_linear.c`.
- Workloads (all on `id`):
  - `select_eq`: `id = (i % N) + 1`
  - `select_gt`: `id > N − 20` (tail, ~20 rows)
  - `select_lt`: `id < 21` (head, ~20 rows)
  - `select_range`: `N/2 <= id <= N/2 + 20` (~21 rows in the middle)
  - `update_eq`: `id = (i % N) + 1`
  - `delete_eq`: `id = N − i`
  - `insert`: sequential ids `1..N`

### Average time per operation

| Metric | N | B+Tree | Linear | Speedup |
|---|---:|---:|---:|---:|
| select_eq | 10,000 | 2.69 µs | 132.67 µs | 49.26× |
| select_eq | 100,000 | 1.59 µs | 5.58 ms | 3,504.73× |
| select_eq | 1,000,000 | 1.72 µs | 48.19 ms | 28,028.41× |
| select_eq | 10,000,000 | 3.21 µs | 249.26 ms | 77,757.95× |
| select_gt | 10,000 | 21.28 µs | 150.19 µs | 7.06× |
| select_gt | 100,000 | 17.84 µs | 4.85 ms | 271.87× |
| select_gt | 1,000,000 | 20.15 µs | 48.41 ms | 2,402.80× |
| select_gt | 10,000,000 | 12.10 µs | 231.81 ms | 19,163.64× |
| select_lt | 10,000 | 32.34 µs | 122.62 µs | 3.79× |
| select_lt | 100,000 | 10.70 µs | 4.77 ms | 445.36× |
| select_lt | 1,000,000 | 23.98 µs | 50.74 ms | 2,115.61× |
| select_lt | 10,000,000 | 21.67 µs | 221.42 ms | 10,219.18× |
| select_range | 10,000 | 26.54 µs | 153.74 µs | 5.79× |
| select_range | 100,000 | 23.24 µs | 5.08 ms | 218.83× |
| select_range | 1,000,000 | 21.90 µs | 52.49 ms | 2,396.06× |
| select_range | 10,000,000 | 17.80 µs | 218.41 ms | 12,270.50× |
| update_eq | 10,000 | 0.303 µs | 102.45 µs | 338.35× |
| update_eq | 100,000 | 0.330 µs | 4.94 ms | 14,979.16× |
| update_eq | 1,000,000 | 0.140 µs | 52.41 ms | 374,375.52× |
| update_eq | 10,000,000 | 1.092 µs | 212.55 ms | 194,605.62× |
| delete_eq | 10,000 | 0.315 µs | 121.42 µs | 385.96× |
| delete_eq | 100,000 | 0.159 µs | 4.93 ms | 31,087.99× |
| delete_eq | 1,000,000 | 0.289 µs | 52.03 ms | 180,300.65× |
| delete_eq | 10,000,000 | 0.289 µs | 212.20 ms | 733,249.92× |
| insert | 10,000 | 30.63 µs | 0.529 µs | 0.02× |
| insert | 100,000 | 14.96 µs | 0.660 µs | 0.04× |
| insert | 1,000,000 | 12.77 µs | 0.484 µs | 0.04× |
| insert | 10,000,000 | 12.96 µs | 0.295 µs | 0.02× |

Speedup = Linear avg ÷ B+Tree avg. A value below 1× means the B+Tree is slower.

### Total time per run (K = 500 ops; insert = N ops)

| Metric | N | B+Tree total | Linear total |
|---|---:|---:|---:|
| select_eq | 10,000 | 1.35 ms | 66.34 ms |
| select_eq | 100,000 | 0.80 ms | 2,790.81 ms |
| select_eq | 1,000,000 | 0.86 ms | 24,093.22 ms |
| select_eq | 10,000,000 | 1.60 ms | 124,630.44 ms |
| update_eq | 10,000,000 | 0.55 ms | 106,274.13 ms |
| delete_eq | 10,000,000 | 0.14 ms | 106,101.26 ms |
| insert | 10,000 | 306.27 ms | 5.29 ms |
| insert | 1,000,000 | 12,769.63 ms | 483.74 ms |
| insert | 10,000,000 | 129,593.56 ms | 2,946.60 ms |

The full table (all metrics, all scales, ns/µs per op) lives in `btree_linear_results.json` and the HTML dashboard.

### Reading the numbers

- **Point lookups are effectively flat.** From 10⁴ to 10⁷ rows (1,000× more data) `select_eq` goes from ~2.7 µs to ~3.2 µs: the tree gains only a level or two, and each query touches a handful of 4 KB pages with a binary search per node. The small bump at 10⁷ is consistent with cache misses once the ~4 GB tree no longer fits in CPU cache.
- **Linear scan grows ~10× per 10× rows** (0.13 ms → 5.6 ms → 48 ms → 249 ms), so the speedup grows almost proportionally to N / log N: 49× → 3,505× → 28,028× → 77,758×.
- **Range queries cost ~10–30 µs, independent of N.** They are a point lookup plus a walk over ~20 rows through `next_leaf`, and each visited row is deserialized, so they sit above `select_eq`. At 10⁴ rows the baseline scans so few pages that the B+Tree win is only 4–7×.
- **`UPDATE` / `DELETE` by id are the fastest operations** (0.14–1.1 µs): one root-to-leaf descent and an in-place write or `memmove` inside a single 20-cell leaf, with no output formatting.
- **Inserts are the trade-off.** ~13 µs/op versus ~0.3–0.5 µs for an append-only layout, because every insert descends the tree and periodically splits nodes, allocates pages and rewrites parent keys. Total build time at 10⁷ rows: ~130 s vs. ~3 s.
- **Why `K` is only 500:** a single linear query at 10⁷ rows takes ~0.25 s, so 5,000 queries would take ~20 minutes. Per-op averages stay comparable across scales; the *Total* columns do not, because K differs from `insert`.
- **Caveats:** single machine, single run, warm OS cache; timings of sub-microsecond operations carry noise (e.g. `update_eq` at 10⁶ appearing faster than at 10⁵). Treat ratios as orders of magnitude rather than exact figures.

### Reproducing

```bash
# Build and run each mode across 1e4, 1e5, 1e6, 1e7 (results are saved after every scale)
python3 run_bench.py --mode btree
python3 run_bench.py --mode linear
# Open btree_linear_1e4_1e7.html and load btree_linear_results.json
```

Or run a single scale manually:

```bash
gcc -O2 -Iinclude bench_btree.c src/table.c src/btree.c src/pager.c src/where.c \
    src/parser.c src/execute.c src/input_buffer.c -o bench_btree
./bench_btree 1000000 500 out.csv
```

The 10⁷ run needs several GB of RAM and a few GB of free disk (the tree is ~4 GB).

## Known limitations

- **No B+Tree rebalancing on delete:** `DELETE` removes cells from a leaf but never merges or redistributes nodes, so heavy deletion leaves sparse or empty leaves in the chain.
- **Sequential inserts only fill leaves ~50%** (11/10 split), roughly doubling page count versus a packed tree.
- Fixed-width rows (196 B) and a single table; `id` is an unsigned 32-bit primary key.
- Non-`id` conditions (`username`, `email`, `OR` across columns) fall back to a full leaf scan.
- No transactions, WAL, or crash safety: pages are written on close.
- The pager keeps every touched page in RAM (no eviction), so 10⁷ rows need several GB.
- Everything is single-threaded.
- File offsets/lengths need 64-bit handling on Windows (fixed via `_lseeki64`); keep an eye on any remaining 32-bit `file_length` fields for files above 4 GB.

## Future work

- Dirty-page tracking so `db_close` only flushes modified pages.
- Page cache with LRU/Clock eviction instead of keeping all pages resident.
- B+Tree `DELETE` with merge/redistribute; bulk-load for sorted inserts.
- Secondary indexes (`username`, `email`) to avoid fallback scans.
- Write-ahead log / transactions (`BEGIN`, `COMMIT`, `ROLLBACK`).
- Richer types (`NULL`, variable-length strings, floats) and multiple tables.
- Unit tests that insert in ascending, descending and random order and validate the tree with `print_tree`.
