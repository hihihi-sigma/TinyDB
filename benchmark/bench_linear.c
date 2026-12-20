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

static void seed_db(Table *db, uint32_t n) {
    Row r;
    for (uint32_t i = 1; i <= n; i++) {
        memset(&r, 0, sizeof(r));
        r.id = i;
        snprintf(r.username, sizeof(r.username), "user%u", i);
        snprintf(r.email, sizeof(r.email), "user%u@mail.com", i);
        table_insert(db, &r);

        if (i % 100000 == 0 || i == n) {
            printf("[seed] i=%u/%u\n", i, n);
            fflush(stdout);
        }
    }
}

static void linear_select_scan(Table *tiny_db, const WhereClause *sql) {
    Cursor *cursor = table_start(tiny_db);
    Row row;
    while (true) {
        void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
        uint32_t num_cells = *leaf_node_num_cells(node);
        while (cursor->cell_num < num_cells) {
            deserialize_row(leaf_node_value(node, cursor->cell_num), &row);
            if (eval_where(sql, &row)) {
                volatile uint32_t keep = row.id;
                (void)keep;
            }
            cursor->cell_num += 1;
        }
        uint32_t next_page = *leaf_node_next_leaf(node);
        if (next_page == 0) break;
        cursor->page_num = next_page;
        cursor->cell_num = 0;
    }
    free(cursor);
}

static void linear_update_scan(Table *tiny_db, const Row *input, const WhereClause *sql) {
    Cursor *cursor = table_start(tiny_db);
    Row row;
    while (true) {
        void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
        uint32_t num_cells = *leaf_node_num_cells(node);
        while (cursor->cell_num < num_cells) {
            void *val_ptr = leaf_node_value(node, cursor->cell_num);
            deserialize_row(val_ptr, &row);
            if (eval_where(sql, &row)) {
                Row updated = *input;
                updated.id = row.id;
                serialize_row(&updated, val_ptr);
            }
            cursor->cell_num += 1;
        }
        uint32_t next_page = *leaf_node_next_leaf(node);
        if (next_page == 0) break;
        cursor->page_num = next_page;
        cursor->cell_num = 0;
    }
    free(cursor);
}

static void linear_delete_scan(Table *tiny_db, const WhereClause *sql) {
    Cursor *cursor = table_start(tiny_db);
    Row row;
    while (true) {
        void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
        uint32_t num_cells = *leaf_node_num_cells(node);
        uint32_t i = cursor->cell_num;
        while (i < num_cells) {
            deserialize_row(leaf_node_value(node, i), &row);
            if (eval_where(sql, &row)) {
                if (i + 1 < num_cells) {
                    memmove(
                        leaf_node_cell(node, i),
                        leaf_node_cell(node, i + 1),
                        (num_cells - i - 1) * LEAF_NODE_CELL_SIZE
                    );
                }
                num_cells -= 1;
                *leaf_node_num_cells(node) = num_cells;
                memset(leaf_node_cell(node, num_cells), 0, LEAF_NODE_CELL_SIZE);
            } else {
                i += 1;
            }
        }
        uint32_t next_page = *leaf_node_next_leaf(node);
        if (next_page == 0) break;
        cursor->page_num = next_page;
        cursor->cell_num = 0;
    }
    free(cursor);
}

static void write_metric(FILE *fp, const char *metric, uint32_t n, uint32_t k, double t0, double t1) {
    double total_ms = (t1 - t0) / 1e6;
    double avg_ns = (k > 0) ? ((t1 - t0) / (double)k) : 0.0;
    fprintf(fp, "linear,%s,%u,%u,%.6f,%.2f\n", metric, n, k, total_ms, avg_ns);
}

int main(int argc, char **argv) {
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
    snprintf(db_path, sizeof(db_path), "build/bench_linear_%u.db", n);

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
        fprintf(stderr, "Cannot open output CSV: %s\n", out_csv);
        return 1;
    }
    fprintf(fp, "mode,metric,n_rows,k_ops,total_ms,avg_ns_per_op\n");

    /* 1. INSERT */
    remove(db_path);
    Table *db = db_open(db_path);
    double t0 = now_ns();
    seed_db(db, n);
    double t1 = now_ns();
    write_metric(fp, "insert", n, n, t0, t1);
    db_close(db);
    remove(db_path);

    /* 2. SELECT */
    remove(db_path);
    db = db_open(db_path);
    seed_db(db, n);

    t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) {
        w_eq.id = (i % n) + 1;
        linear_select_scan(db, &w_eq);
    }
    t1 = now_ns();
    write_metric(fp, "select_eq", n, k, t0, t1);

    t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) linear_select_scan(db, &w_gt);
    t1 = now_ns();
    write_metric(fp, "select_gt", n, k, t0, t1);

    t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) linear_select_scan(db, &w_lt);
    t1 = now_ns();
    write_metric(fp, "select_lt", n, k, t0, t1);

    t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) linear_select_scan(db, &w_rng);
    t1 = now_ns();
    write_metric(fp, "select_range", n, k, t0, t1);

    db_close(db);
    remove(db_path);

    /* 3. UPDATE */
    remove(db_path);
    db = db_open(db_path);
    seed_db(db, n);
    t0 = now_ns();
    for (uint32_t i = 0; i < k; i++) {
        uint32_t tid = (i % n) + 1;
        w_eq.id = tid;
        upd.id = tid;
        linear_update_scan(db, &upd, &w_eq);
    }
    t1 = now_ns();
    write_metric(fp, "update_eq", n, k, t0, t1);
    db_close(db);
    remove(db_path);

    /* 4. DELETE */
    remove(db_path);
    db = db_open(db_path);
    seed_db(db, n);
    uint32_t del_count = (k < n) ? k : n;
    t0 = now_ns();
    for (uint32_t i = 0; i < del_count; i++) {
        uint32_t tid = n - i;
        w_eq.id = tid;
        linear_delete_scan(db, &w_eq);
    }
    t1 = now_ns();
    write_metric(fp, "delete_eq", n, del_count, t0, t1);
    db_close(db);
    remove(db_path);

    fclose(fp);
    return 0;
}