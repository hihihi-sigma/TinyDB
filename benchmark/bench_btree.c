#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include "table.h"
#include "btree.h"
#include "pager.h"
#include "where.h"

#ifdef TINYDB_STATS
extern uint64_t g_stat_reads;
extern uint64_t g_stat_writes;
extern uint64_t g_stat_seeks;
extern uint64_t g_stat_page_allocs;
extern uint64_t g_stat_page_gets;

typedef struct {
    uint64_t reads, writes, seeks, allocs, gets;
} StatSnap;

static StatSnap stat_snap(void) {
    StatSnap s = {g_stat_reads, g_stat_writes, g_stat_seeks, g_stat_page_allocs, g_stat_page_gets};
    return s;
}

static void emit_phase(FILE *fp, const char *mode, const char *metric,
                       uint32_t n, uint32_t ops, StatSnap before, double t0_ns, double t1_ns) {
    StatSnap after = stat_snap();
    double dt_ns = (t1_ns >= t0_ns) ? (t1_ns - t0_ns) : 0.0;
    double ms = dt_ns / 1e6;
    double ns_op = (ops > 0) ? (dt_ns / (double)ops) : 0.0;

    uint64_t dr = after.reads - before.reads;
    uint64_t dw = after.writes - before.writes;
    uint64_t ds = after.seeks - before.seeks;
    uint64_t da = after.allocs - before.allocs;
    uint64_t dg = after.gets - before.gets;

    fprintf(stderr,
            "[STATS][%s][%s] ops=%u ms=%.3f ns/op=%.2f "
            "reads=%llu writes=%llu seeks=%llu allocs=%llu gets=%llu "
            "gets/op=%.2f allocs/op=%.4f\n",
            mode, metric, ops, ms, ns_op,
            (unsigned long long)dr, (unsigned long long)dw, (unsigned long long)ds,
            (unsigned long long)da, (unsigned long long)dg,
            ops ? (double)dg / ops : 0.0, ops ? (double)da / ops : 0.0);

    fprintf(fp, "%s,%s,%u,%u,%.6f,%.2f,%llu,%llu,%llu,%llu,%llu\n",
            mode, metric, n, ops, ms, ns_op,
            (unsigned long long)dr, (unsigned long long)dw, (unsigned long long)ds,
            (unsigned long long)da, (unsigned long long)dg);
}
#else
typedef struct { int dummy; } StatSnap;
static StatSnap stat_snap(void) { StatSnap s = {0}; return s; }
static void emit_phase(FILE *fp, const char *mode, const char *metric,
                       uint32_t n, uint32_t ops, StatSnap before, double t0_ns, double t1_ns) {
    (void)before;
    double dt_ns = (t1_ns >= t0_ns) ? (t1_ns - t0_ns) : 0.0;
    double ms = dt_ns / 1e6;
    double ns_op = (ops > 0) ? (dt_ns / (double)ops) : 0.0;
    fprintf(fp, "%s,%s,%u,%u,%.6f,%.2f,0,0,0,0,0\n", mode, metric, n, ops, ms, ns_op);
}
#endif

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

/* --- Deterministic PRNG (xorshift32) & Fisher-Yates Shuffle --- */
static uint32_t rng_next(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static uint32_t *make_shuffled_ids(uint32_t n, uint32_t seed) {
    uint32_t *arr = malloc((size_t)n * sizeof(uint32_t));
    if (!arr) return NULL;
    for (uint32_t i = 0; i < n; i++) arr[i] = i + 1;
    uint32_t st = seed ? seed : 0x12345678u;
    for (uint32_t i = n - 1; i > 0; i--) {
        uint32_t j = rng_next(&st) % (i + 1);
        uint32_t tmp = arr[i];
        arr[i] = arr[j];
        arr[j] = tmp;
    }
    return arr;
}

static uint32_t *make_random_queries(uint32_t n, uint32_t k, uint32_t seed) {
    uint32_t *q = malloc((size_t)k * sizeof(uint32_t));
    if (!q) return NULL;
    uint32_t st = seed ? seed : 0x87654321u;
    for (uint32_t i = 0; i < k; i++) {
        q[i] = (rng_next(&st) % n) + 1;
    }
    return q;
}

static WhereClause make_cond_id(CompareOp op, uint32_t id) {
    WhereClause w = {0};
    w.type = TYPE_COND; w.col = WHERE_ID; w.op = op; w.id = id;
    return w;
}

static WhereClause make_and_id_range(CompareOp lo_op, uint32_t lo_id,
                                     CompareOp hi_op, uint32_t hi_id,
                                     WhereClause *left, WhereClause *right) {
    memset(left, 0, sizeof(*left)); memset(right, 0, sizeof(*right));
    left->type = TYPE_COND; left->col = WHERE_ID; left->op = lo_op; left->id = lo_id;
    right->type = TYPE_COND; right->col = WHERE_ID; right->op = hi_op; right->id = hi_id;
    WhereClause root = {0};
    root.type = TYPE_AND; root.left = left; root.right = right;
    return root;
}

static void silence_stdout(void) {
#ifdef _WIN32
    FILE *f = freopen("NUL", "w", stdout);
#else
    FILE *f = freopen("/dev/null", "w", stdout);
#endif
    (void)f;
}

static int seed_db(Table *db, uint32_t n) {
    Row r;
    for (uint32_t i = 1; i <= n; i++) {
        memset(&r, 0, sizeof(r));
        r.id = i;
        snprintf(r.username, sizeof(r.username), "user%u", i);
        snprintf(r.email, sizeof(r.email), "user%u@mail.com", i);
        if (table_insert(db, &r) != EXECUTE_SUCCESS) return -1;
    }
    return 0;
}

static int seed_db_random(Table *db, const uint32_t *ids, uint32_t n) {
    Row r;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t id = ids[i];
        memset(&r, 0, sizeof(r));
        r.id = id;
        snprintf(r.username, sizeof(r.username), "user%u", id);
        snprintf(r.email, sizeof(r.email), "user%u@mail.com", id);
        if (table_insert(db, &r) != EXECUTE_SUCCESS) return -1;
    }
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stderr, NULL, _IONBF, 0);
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <n_rows> <k_queries> <out_csv_path>\n", argv[0]);
        return 1;
    }
    uint32_t n = (uint32_t)strtoul(argv[1], NULL, 10);
    uint32_t k = (uint32_t)strtoul(argv[2], NULL, 10);
    const char *out_csv = argv[3];
    if (!n) n = 1;
    if (!k) k = 1;

    char db_path[256];
    snprintf(db_path, sizeof(db_path), "build/bench_btree_%u.db", n);

    FILE *fp = fopen(out_csv, "w");
    if (!fp) { perror("fopen"); return 1; }
    fprintf(fp, "mode,metric,n_rows,ops,total_ms,avg_ns_per_op,reads,writes,seeks,allocs,gets\n");
    silence_stdout();

    /* 1. SEQUENTIAL INSERT + CLOSE_FLUSH */
    remove(db_path);
    Table *db = db_open(db_path);
    StatSnap s_ins0 = stat_snap();
    double t_ins0 = now_ns();
    if (seed_db(db, n) != 0) return 1;
    double t_ins1 = now_ns();
    emit_phase(fp, "btree", "insert", n, n, s_ins0, t_ins0, t_ins1);

    StatSnap s_cls0 = stat_snap();
    double t_cls0 = now_ns();
    db_close(db);
    double t_cls1 = now_ns();
    emit_phase(fp, "btree", "close_flush", n, n, s_cls0, t_cls0, t_cls1);
    emit_phase(fp, "btree", "insert_total", n, n, s_ins0, t_ins0, t_cls1);

    /* 2. COLD SELECT_EQ */
    db = db_open(db_path);
    WhereClause w_eq = make_cond_id(OP_EQ, 1);
    StatSnap s0 = stat_snap();
    double t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) {
        w_eq.id = (i % n) + 1;
        table_select_at(db, &w_eq);
    }
    double t1 = now_ns();
    emit_phase(fp, "btree", "cold_select_eq", n, k, s0, t0, t1);

    /* 3. WARM SEQUENTIAL SELECT_* */
    uint32_t gt_target = (n > 20) ? (n - 20) : 1;
    uint32_t lt_target = (n > 20) ? 21 : (n + 1);
    WhereClause w_gt = make_cond_id(OP_GT, gt_target);
    WhereClause w_lt = make_cond_id(OP_LT, lt_target);
    WhereClause rl, rr;
    WhereClause w_rng = make_and_id_range(OP_GTE, (n > 50) ? (n / 2) : 1,
                                           OP_LTE, (n > 50) ? (n / 2 + 20) : n, &rl, &rr);

    s0 = stat_snap(); t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) { w_eq.id = (i % n) + 1; table_select_at(db, &w_eq); }
    t1 = now_ns();
    emit_phase(fp, "btree", "select_eq", n, k, s0, t0, t1);

    s0 = stat_snap(); t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) table_select_at(db, &w_gt);
    t1 = now_ns();
    emit_phase(fp, "btree", "select_gt", n, k, s0, t0, t1);

    s0 = stat_snap(); t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) table_select_at(db, &w_lt);
    t1 = now_ns();
    emit_phase(fp, "btree", "select_lt", n, k, s0, t0, t1);

    s0 = stat_snap(); t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) table_select_at(db, &w_rng);
    t1 = now_ns();
    emit_phase(fp, "btree", "select_range", n, k, s0, t0, t1);

    /* 4. SEQUENTIAL UPDATE & DELETE */
    Row upd = {0};
    snprintf(upd.username, sizeof(upd.username), "upd_user");
    snprintf(upd.email, sizeof(upd.email), "upd@mail.com");

    s0 = stat_snap(); t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) {
        uint32_t tid = (i % n) + 1;
        w_eq.id = tid; upd.id = tid;
        table_update_at(db, &upd, &w_eq);
    }
    t1 = now_ns();
    emit_phase(fp, "btree", "update_eq", n, k, s0, t0, t1);

    uint32_t del_count = (k < n) ? k : n;
    s0 = stat_snap(); t0 = now_ns();
    for (uint32_t i = 0; i < del_count; i++) {
        w_eq.id = n - i;
        table_delete_at(db, &w_eq);
    }
    t1 = now_ns();
    emit_phase(fp, "btree", "delete_eq", n, del_count, s0, t0, t1);
    db_close(db);

    /* 5. RANDOM WORKLOAD (RAND_INSERT, RAND_SELECT_EQ, RAND_UPDATE_EQ, RAND_DELETE_EQ) */
    uint32_t *shuffled_ins = make_shuffled_ids(n, 0x12345678u);
    uint32_t *shuffled_del = make_shuffled_ids(n, 0x9E3779B9u);
    uint32_t *rand_q_sel   = make_random_queries(n, k, 0x11112222u);
    uint32_t *rand_q_upd   = make_random_queries(n, k, 0x33334444u);
    if (!shuffled_ins || !shuffled_del || !rand_q_sel || !rand_q_upd) return 1;

    remove(db_path);
    db = db_open(db_path);
    s0 = stat_snap(); t0 = now_ns();
    if (seed_db_random(db, shuffled_ins, n) != 0) return 1;
    t1 = now_ns();
    emit_phase(fp, "btree", "rand_insert", n, n, s0, t0, t1);

    s0 = stat_snap(); t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) {
        w_eq.id = rand_q_sel[i];
        table_select_at(db, &w_eq);
    }
    t1 = now_ns();
    emit_phase(fp, "btree", "rand_select_eq", n, k, s0, t0, t1);

    s0 = stat_snap(); t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) {
        uint32_t tid = rand_q_upd[i];
        w_eq.id = tid; upd.id = tid;
        table_update_at(db, &upd, &w_eq);
    }
    t1 = now_ns();
    emit_phase(fp, "btree", "rand_update_eq", n, k, s0, t0, t1);

    s0 = stat_snap(); t0 = now_ns();
    for (uint32_t i = 0; i < del_count; i++) {
        w_eq.id = shuffled_del[i];
        table_delete_at(db, &w_eq);
    }
    t1 = now_ns();
    emit_phase(fp, "btree", "rand_delete_eq", n, del_count, s0, t0, t1);

    db_close(db);
    free(shuffled_ins);
    free(shuffled_del);
    free(rand_q_sel);
    free(rand_q_upd);
    remove(db_path);
    fclose(fp);
    return 0;
}