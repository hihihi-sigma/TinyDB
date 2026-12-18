#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "table.h"
#include "btree.h"
#include "where.h"

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static WhereClause make_cond_id(CompareOp op, uint32_t id) {
    WhereClause w;
    memset(&w, 0, sizeof(w));
    w.type = TYPE_COND;
    w.col = WHERE_ID;
    w.op = op;
    w.id = id;
    return w;
}

static WhereClause make_and_id_range(CompareOp lo_op, uint32_t lo_id,
                                     CompareOp hi_op, uint32_t hi_id,
                                     WhereClause *left, WhereClause *right) {
    memset(left, 0, sizeof(*left));
    memset(right, 0, sizeof(*right));
    left->type = TYPE_COND; left->col = WHERE_ID; left->op = lo_op; left->id = lo_id;
    right->type = TYPE_COND; right->col = WHERE_ID; right->op = hi_op; right->id = hi_id;

    WhereClause root;
    memset(&root, 0, sizeof(root));
    root.type = TYPE_AND;
    root.left = left;
    root.right = right;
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
        if (i <= 30 || i % 100 == 0) {
            fprintf(stderr, "[seed] inserting i=%u\n", i);
        }
        memset(&r, 0, sizeof(r));
        r.id = i;
        snprintf(r.username, sizeof(r.username), "user%u", i);
        snprintf(r.email, sizeof(r.email), "user%u@mail.com", i);
        ExecuteResult res = table_insert(db, &r);
        if (res != EXECUTE_SUCCESS) {
            fprintf(stderr, "[ERR] table_insert failed at i=%u (res=%d)\n", i, (int)res);
            fflush(stderr);
            return -1;
        }
    }
    return 0;
}

static void write_metric(FILE *fp, const char *metric, uint32_t n, uint32_t k, double t0, double t1) {
    double total_ms = (t1 - t0) / 1e6;
    double avg_ns = (k > 0) ? ((t1 - t0) / (double)k) : 0.0;
    fprintf(fp, "btree,%s,%u,%u,%.6f,%.2f\n", metric, n, k, total_ms, avg_ns);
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
    if (n == 0) n = 1;
    if (k == 0) k = 1;

    char db_path[256];
    snprintf(db_path, sizeof(db_path), "bench_btree_%u.db", n);

    WhereClause w_eq = make_cond_id(OP_EQ, 1);
    uint32_t gt_target = (n > 20) ? (n - 20) : 1;
    uint32_t lt_target = (n > 20) ? 21 : (n + 1);
    WhereClause w_gt = make_cond_id(OP_GT, gt_target);
    WhereClause w_lt = make_cond_id(OP_LT, lt_target);

    WhereClause rng_l, rng_r;
    uint32_t lo_id = (n > 50) ? (n / 2) : 1;
    uint32_t hi_id = (n > 50) ? (n / 2 + 20) : n;
    WhereClause w_rng = make_and_id_range(OP_GTE, lo_id, OP_LTE, hi_id, &rng_l, &rng_r);

    Row upd;
    memset(&upd, 0, sizeof(upd));
    snprintf(upd.username, sizeof(upd.username), "upd_user");
    snprintf(upd.email, sizeof(upd.email), "upd@mail.com");

    FILE *fp = fopen(out_csv, "w");
    if (!fp) {
        perror("[ERR] fopen out_csv");
        return 1;
    }
    fprintf(fp, "mode,metric,n_rows,k_ops,total_ms,avg_ns_per_op\n");

    silence_stdout();

    /* 1. INSERT */
    fprintf(stderr, "[STEP] insert N=%u\n", n);
    remove(db_path);
    Table *db = db_open(db_path);
    if (!db) {
        fprintf(stderr, "[ERR] db_open failed on insert (%s)\n", db_path);
        fclose(fp);
        return 1;
    }
    double t0 = now_ns();
    if (seed_db(db, n) != 0) {
        db_close(db);
        fclose(fp);
        return 1;
    }
    double t1 = now_ns();
    write_metric(fp, "insert", n, n, t0, t1);
    db_close(db);
    remove(db_path);

    /* 2. SELECT */
    fprintf(stderr, "[STEP] select N=%u K=%u\n", n, k);
    remove(db_path);
    db = db_open(db_path);
    if (!db || seed_db(db, n) != 0) {
        fprintf(stderr, "[ERR] setup failed before select\n");
        if (db) db_close(db);
        fclose(fp);
        return 1;
    }

    t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) {
        w_eq.id = (i % n) + 1;
        table_select_at(db, &w_eq);
    }
    t1 = now_ns();
    write_metric(fp, "select_eq", n, k, t0, t1);

    t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) table_select_at(db, &w_gt);
    t1 = now_ns();
    write_metric(fp, "select_gt", n, k, t0, t1);

    t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) table_select_at(db, &w_lt);
    t1 = now_ns();
    write_metric(fp, "select_lt", n, k, t0, t1);

    t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) table_select_at(db, &w_rng);
    t1 = now_ns();
    write_metric(fp, "select_range", n, k, t0, t1);

    db_close(db);
    remove(db_path);

    /* 3. UPDATE */
    fprintf(stderr, "[STEP] update N=%u K=%u\n", n, k);
    remove(db_path);
    db = db_open(db_path);
    if (!db || seed_db(db, n) != 0) {
        fprintf(stderr, "[ERR] setup failed before update\n");
        if (db) db_close(db);
        fclose(fp);
        return 1;
    }
    t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) {
        uint32_t tid = (i % n) + 1;
        w_eq.id = tid;
        upd.id = tid;
        table_update_at(db, &upd, &w_eq);
    }
    t1 = now_ns();
    write_metric(fp, "update_eq", n, k, t0, t1);
    db_close(db);
    remove(db_path);

    /* 4. DELETE */
    fprintf(stderr, "[STEP] delete N=%u\n", n);
    remove(db_path);
    db = db_open(db_path);
    if (!db || seed_db(db, n) != 0) {
        fprintf(stderr, "[ERR] setup failed before delete\n");
        if (db) db_close(db);
        fclose(fp);
        return 1;
    }
    uint32_t del_count = (k < n) ? k : n;
    t0 = now_ns();
    for (uint32_t i = 0; i < del_count; i++) {
        uint32_t tid = n - i;
        w_eq.id = tid;
        table_delete_at(db, &w_eq);
    }
    t1 = now_ns();
    write_metric(fp, "delete_eq", n, del_count, t0, t1);
    db_close(db);
    remove(db_path);

    fclose(fp);
    fprintf(stderr, "[DONE] N=%u\n", n);
    return 0;
}