#include "table.h"
#include "btree.h"

void table_init(Table *table){
    if(table == NULL) return;
    memset(table, 0, sizeof(Table));
}

void Print_Row(const Row *row){
    printf("%u %s %s\n", row->id, row->username, row->email);
}

Table *db_open(const char *filename){
    Pager *pager = pager_open(filename);
    if(pager == NULL){
        LOG_ERR("pager_open failed in db_open");
        return NULL;
    }
    Table *table = malloc(sizeof(Table));
    if(table == NULL){
        LOG_ERR("Malloc Table failed in db_open");
        pager_close(pager);
        return NULL;
    }
    table->pager = pager;
    table->root_page_num = 0;
    if(pager->file_length == 0){
        void *root_node = pager_new_page(pager, &table->root_page_num);
        if(root_node == NULL){
            LOG_ERR("Allocate root_node failed in db_open");
            free(table);
            pager_close(pager);
            return NULL;
        }
        initialize_leaf_node(root_node);
        set_node_root(root_node, true);
        pager_unpin_page(pager, table->root_page_num, true);
    }
    table->root_node = pager_fetch_page(pager, table->root_page_num);
    if(table->root_node == NULL){
        LOG_ERR("Pin root_node failed in db_open");
        free(table);
        pager_close(pager);
        return NULL;
    }
    return table;
}

void db_close(Table *table){
    if(table == NULL) return;
    if(table->root_node != NULL){
        pager_unpin_page(table->pager, table->root_page_num, false);
        table->root_node = NULL;
    }
    pager_close(table->pager);
    free(table);
}

bool is_exact_id_eq(const WhereClause *sql) {
    return sql != NULL &&
           sql->type == TYPE_COND &&
           sql->col == WHERE_ID &&
           sql->op == OP_EQ;
}

bool is_id_range_cond(const WhereClause *sql) {
    return sql != NULL &&
           sql->type == TYPE_COND &&
           sql->col == WHERE_ID &&
           (sql->op == OP_GT || sql->op == OP_GTE ||
            sql->op == OP_LT || sql->op == OP_LTE);
}

ExecuteResult table_insert(Table *table, const Row *input) {
    if (table == NULL || input == NULL) return EXECUTE_NULL;

    Cursor cursor;
    if (!table_find(table, input->id, &cursor)) {
        LOG_ERR("table_find failed in table_insert");
        return EXECUTE_NULL;
    }

    void *node = cursor.node;
    if (node == NULL) {
        LOG_ERR("Cursor node is NULL in table_insert");
        return EXECUTE_NULL;
    }

    uint32_t num_cells = *leaf_node_num_cells(node);
    if (cursor.cell_num < num_cells) {
        uint32_t key_at_index = *leaf_node_key(node, cursor.cell_num);
        if (key_at_index == input->id) {
            pager_unpin_page(table->pager, cursor.page_num, false);
            cursor.node = NULL;
            return EXECUTE_DUPLICATE_ID;
        }
    }

    // leaf_node_insert sẽ trực tiếp dùng cursor.node và tự unpin khi xong
    leaf_node_insert(&cursor, input->id, (Row *)input);
    return EXECUTE_SUCCESS;
}

ExecuteResult table_select_at(Table *table, const WhereClause *sql) {
    if (table == NULL || sql == NULL) return EXECUTE_NULL;

    bool is_id_cond = (sql->type == TYPE_COND && sql->col == WHERE_ID);

    // 1. WHERE id = x
    if (is_id_cond && sql->op == OP_EQ) {
        Cursor cursor;
        if (!table_find(table, sql->id, &cursor)) {
            LOG_ERR("table_find failed in table_select_at (OP_EQ)");
            return EXECUTE_NULL;
        }
        void *node = cursor.node;
        uint32_t num_cells = *leaf_node_num_cells(node);

        ExecuteResult res = EXECUTE_NOT_FOUND;
        if (cursor.cell_num < num_cells &&
            *leaf_node_key(node, cursor.cell_num) == sql->id) {
            Row row;
            deserialize_leaf_value(sql->id, leaf_node_value(node, cursor.cell_num), &row);
            Print_Row(&row);
            res = EXECUTE_SUCCESS;
        }
        pager_unpin_page(table->pager, cursor.page_num, false);
        return res;
    }

    // 2. WHERE id >= x hoặc id > x
    if (is_id_cond && (sql->op == OP_GTE || sql->op == OP_GT)) {
        Cursor cursor;
        if (!table_find(table, sql->id, &cursor)) {
            LOG_ERR("table_find failed in table_select_at (OP_GTE/GT)");
            return EXECUTE_NULL;
        }
        bool found = false;
        Row row;
        void *node = cursor.node;

        while (node != NULL) {
            uint32_t num_cells = *leaf_node_num_cells(node);

            if (sql->op == OP_GT && cursor.cell_num < num_cells &&
                *leaf_node_key(node, cursor.cell_num) == sql->id) {
                cursor.cell_num += 1;
            }

            while (cursor.cell_num < num_cells) {
                uint32_t cell_id = *leaf_node_key(node, cursor.cell_num);
                deserialize_leaf_value(cell_id, leaf_node_value(node, cursor.cell_num), &row);
                Print_Row(&row);
                found = true;
                cursor.cell_num += 1;
            }

            uint32_t next_page = *leaf_node_next_leaf(node);
            pager_unpin_page(table->pager, cursor.page_num, false);
            if (next_page == 0) break;

            cursor.page_num = next_page;
            cursor.cell_num = 0;
            node = pager_fetch_page(table->pager, next_page);
        }

        return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
    }

    // 3. WHERE id <= x hoặc id < x
    if (is_id_cond && (sql->op == OP_LTE || sql->op == OP_LT)) {
        Cursor cursor;
        if (!table_start(table, &cursor)) {
            LOG_ERR("table_start failed in table_select_at (OP_LTE/LT)");
            return EXECUTE_NULL;
        }
        bool found = false;
        bool done = false;
        Row row;
        void *node = cursor.node;

        while (!done && node != NULL) {
            uint32_t num_cells = *leaf_node_num_cells(node);

            while (cursor.cell_num < num_cells) {
                uint32_t cell_id = *leaf_node_key(node, cursor.cell_num);
                if ((sql->op == OP_LT  && cell_id >= sql->id) ||
                    (sql->op == OP_LTE && cell_id >  sql->id)) {
                    done = true;
                    break;
                }

                deserialize_leaf_value(cell_id, leaf_node_value(node, cursor.cell_num), &row);
                Print_Row(&row);
                found = true;
                cursor.cell_num += 1;
            }

            uint32_t next_page = *leaf_node_next_leaf(node);
            pager_unpin_page(table->pager, cursor.page_num, false);
            if (done || next_page == 0) break;

            cursor.page_num = next_page;
            cursor.cell_num = 0;
            node = pager_fetch_page(table->pager, next_page);
        }

        return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
    }

    // 4. Dạng khoảng trên id: a <= id <= b
    if (sql->type == TYPE_AND &&
        sql->left != NULL && sql->right != NULL &&
        sql->left->type == TYPE_COND && sql->left->col == WHERE_ID &&
        sql->right->type == TYPE_COND && sql->right->col == WHERE_ID) {

        bool has_lower = false, has_upper = false;
        uint32_t lower_id = 0, upper_id = 0;
        CompareOp upper_op = OP_LTE;

        const WhereClause *sides[2] = { sql->left, sql->right };
        for (int k = 0; k < 2; k++) {
            if (sides[k]->op == OP_GTE || sides[k]->op == OP_GT) {
                if (!has_lower || sides[k]->id > lower_id) {
                    has_lower = true;
                    lower_id = sides[k]->id;
                }
            } else if (sides[k]->op == OP_LTE || sides[k]->op == OP_LT) {
                if (!has_upper || sides[k]->id < upper_id) {
                    has_upper = true;
                    upper_id = sides[k]->id;
                    upper_op = sides[k]->op;
                }
            }
        }

        if (has_lower && has_upper) {
            if (lower_id > upper_id) return EXECUTE_NOT_FOUND;

            Cursor cursor;
            if (!table_find(table, lower_id, &cursor)) {
                LOG_ERR("table_find failed in table_select_at (RANGE)");
                return EXECUTE_NULL;
            }
            bool found = false;
            bool done = false;
            Row row;
            void *node = cursor.node;

            while (!done && node != NULL) {
                uint32_t num_cells = *leaf_node_num_cells(node);

                while (cursor.cell_num < num_cells) {
                    uint32_t cell_id = *leaf_node_key(node, cursor.cell_num);
                    bool over = (upper_op == OP_LT) ? (cell_id >= upper_id)
                                                    : (cell_id >  upper_id);
                    if (over) {
                        done = true;
                        break;
                    }

                    deserialize_leaf_value(cell_id, leaf_node_value(node, cursor.cell_num), &row);
                    if (eval_where(sql, &row)) {
                        Print_Row(&row);
                        found = true;
                    }

                    cursor.cell_num += 1;
                }
                uint32_t next_page = *leaf_node_next_leaf(node);
                pager_unpin_page(table->pager, cursor.page_num, false);
                if (done || next_page == 0) break;

                cursor.page_num = next_page;
                cursor.cell_num = 0;
                node = pager_fetch_page(table->pager, next_page);
            }

            return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
        }
    }

    // 5. Full scan
    Cursor cursor;
    if (!table_start(table, &cursor)) {
        LOG_ERR("table_start failed in table_select_at (SCAN)");
        return EXECUTE_NULL;
    }
    bool found = false;
    Row row;
    void *node = cursor.node;

    while (node != NULL) {
        uint32_t num_cells = *leaf_node_num_cells(node);

        while (cursor.cell_num < num_cells) {
            uint32_t cell_id = *leaf_node_key(node, cursor.cell_num);
            deserialize_leaf_value(cell_id, leaf_node_value(node, cursor.cell_num), &row);
            if (eval_where(sql, &row)) {
                Print_Row(&row);
                found = true;
            }
            cursor.cell_num += 1;
        }

        uint32_t next_page = *leaf_node_next_leaf(node);
        pager_unpin_page(table->pager, cursor.page_num, false);
        if (next_page == 0) break;

        cursor.page_num = next_page;
        cursor.cell_num = 0;
        node = pager_fetch_page(table->pager, next_page);
    }

    return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
}

ExecuteResult table_update_at(Table *table, Row *input, const WhereClause *sql) {
    if (table == NULL || input == NULL || sql == NULL) return EXECUTE_NULL;

    bool is_id_cond = (sql->type == TYPE_COND && sql->col == WHERE_ID);
    bool is_modified = false;

    // 1. WHERE id = x
    if (is_id_cond && sql->op == OP_EQ) {
        Cursor cursor;
        if (!table_find(table, sql->id, &cursor)) {
            LOG_ERR("table_find failed in table_update_at (OP_EQ)");
            return EXECUTE_NULL;
        }
        void *node = cursor.node;
        uint32_t num_cells = *leaf_node_num_cells(node);

        ExecuteResult res = EXECUTE_NOT_FOUND;
        if (cursor.cell_num < num_cells &&
            *leaf_node_key(node, cursor.cell_num) == sql->id) {
            is_modified = true;
            Row updated = *input;
            serialize_leaf_value(&updated, leaf_node_value(node, cursor.cell_num));
            res = EXECUTE_SUCCESS;
        }
        pager_unpin_page(table->pager, cursor.page_num, is_modified);
        return res;
    }

    // 2. WHERE id >= x hoặc id > x
    if (is_id_cond && (sql->op == OP_GTE || sql->op == OP_GT)) {
        Cursor cursor;
        if (!table_find(table, sql->id, &cursor)) {
            LOG_ERR("table_find failed in table_update_at (OP_GTE/GT)");
            return EXECUTE_NULL;
        }
        bool found = false;
        Row updated = *input;
        void *node = cursor.node;

        while (node != NULL) {
            uint32_t num_cells = *leaf_node_num_cells(node);
            is_modified = false;

            if (sql->op == OP_GT && cursor.cell_num < num_cells &&
                *leaf_node_key(node, cursor.cell_num) == sql->id) {
                cursor.cell_num += 1;
            }

            while (cursor.cell_num < num_cells) {
                serialize_leaf_value(&updated, leaf_node_value(node, cursor.cell_num));
                is_modified = true;
                found = true;
                cursor.cell_num += 1;
            }

            uint32_t next_page = *leaf_node_next_leaf(node);
            pager_unpin_page(table->pager, cursor.page_num, is_modified);
            if (next_page == 0) break;

            cursor.page_num = next_page;
            cursor.cell_num = 0;
            node = pager_fetch_page(table->pager, next_page);
        }

        return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
    }

    // 3. WHERE id <= x hoặc id < x
    if (is_id_cond && (sql->op == OP_LTE || sql->op == OP_LT)) {
        Cursor cursor;
        if (!table_start(table, &cursor)) {
            LOG_ERR("table_start failed in table_update_at (OP_LTE/LT)");
            return EXECUTE_NULL;
        }
        bool found = false;
        bool done = false;
        Row updated = *input;
        void *node = cursor.node;

        while (!done && node != NULL) {
            uint32_t num_cells = *leaf_node_num_cells(node);
            is_modified = false;

            while (cursor.cell_num < num_cells) {
                uint32_t cell_id = *leaf_node_key(node, cursor.cell_num);

                if ((sql->op == OP_LT  && cell_id >= sql->id) ||
                    (sql->op == OP_LTE && cell_id >  sql->id)) {
                    done = true;
                    break;
                }
                serialize_leaf_value(&updated, leaf_node_value(node, cursor.cell_num));
                is_modified = true;
                found = true;
                cursor.cell_num += 1;
            }

            uint32_t next_page = *leaf_node_next_leaf(node);
            pager_unpin_page(table->pager, cursor.page_num, is_modified);

            if(done || next_page == 0) break;

            cursor.page_num = next_page;
            cursor.cell_num = 0;
            node = pager_fetch_page(table->pager, next_page);
        }

        return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
    }

    // 4. Dạng khoảng trên id: a <= id <= b
    if (sql->type == TYPE_AND &&
        sql->left != NULL && sql->right != NULL &&
        sql->left->type == TYPE_COND && sql->left->col == WHERE_ID &&
        sql->right->type == TYPE_COND && sql->right->col == WHERE_ID) {

        bool has_lower = false, has_upper = false;
        uint32_t lower_id = 0, upper_id = 0;
        CompareOp upper_op = OP_LTE;

        const WhereClause *sides[2] = { sql->left, sql->right };
        for (int k = 0; k < 2; k++) {
            if (sides[k]->op == OP_GTE || sides[k]->op == OP_GT) {
                if (!has_lower || sides[k]->id > lower_id) {
                    has_lower = true;
                    lower_id = sides[k]->id;
                }
            } else if (sides[k]->op == OP_LTE || sides[k]->op == OP_LT) {
                if (!has_upper || sides[k]->id < upper_id) {
                    has_upper = true;
                    upper_id = sides[k]->id;
                    upper_op = sides[k]->op;
                }
            }
        }

        if (has_lower && has_upper) {
            if (lower_id > upper_id) return EXECUTE_NOT_FOUND;

            Cursor cursor;
            if (!table_find(table, lower_id, &cursor)) {
                LOG_ERR("table_find failed in table_update_at (RANGE)");
                return EXECUTE_NULL;
            }
            bool found = false;
            bool done = false;
            Row row;
            Row updated = *input;
            void *node = cursor.node;

            while (!done && node != NULL) {
                uint32_t num_cells = *leaf_node_num_cells(node);
                is_modified = false;

                while (cursor.cell_num < num_cells) {
                    uint32_t cell_id = *leaf_node_key(node, cursor.cell_num);
                    bool over = (upper_op == OP_LT) ? (cell_id >= upper_id)
                                                    : (cell_id >  upper_id);
                    if (over) {
                        done = true;
                        break;
                    }

                    row.id = cell_id;
                    if (eval_where(sql, &row)) {
                        is_modified = true;
                        serialize_leaf_value(&updated, leaf_node_value(node, cursor.cell_num));
                        found = true;
                    }

                    cursor.cell_num += 1;
                }
                uint32_t next_page = *leaf_node_next_leaf(node);
                pager_unpin_page(table->pager, cursor.page_num, is_modified);

                if (done || next_page == 0) break;

                cursor.page_num = next_page;
                cursor.cell_num = 0;
                node = pager_fetch_page(table->pager, next_page);
            }

            return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
        }
    }

    // 5. Full scan
    Cursor cursor;
    if (!table_start(table, &cursor)) {
        LOG_ERR("table_start failed in table_update_at (SCAN)");
        return EXECUTE_NULL;
    }
    bool found = false;
    Row row;
    void *node = cursor.node;

    while (node != NULL) {
        uint32_t num_cells = *leaf_node_num_cells(node);
        is_modified = false;

        while (cursor.cell_num < num_cells) {
            void *val_ptr = leaf_node_value(node, cursor.cell_num);
            uint32_t cell_id = *leaf_node_key(node, cursor.cell_num);
            deserialize_leaf_value(cell_id, val_ptr, &row);

            if (eval_where(sql, &row)) {
                is_modified = true;
                serialize_leaf_value(input, val_ptr);
                found = true;
            }
            cursor.cell_num += 1;
        }

        uint32_t next_page = *leaf_node_next_leaf(node);
        pager_unpin_page(table->pager, cursor.page_num, is_modified);
        if (next_page == 0) break;

        cursor.page_num = next_page;
        cursor.cell_num = 0;
        node = pager_fetch_page(table->pager, next_page);
    }

    return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
}

ExecuteResult table_delete_at(Table *table, const WhereClause *sql) {
    if (table == NULL || sql == NULL) return EXECUTE_NULL;

    bool is_id_cond = (sql->type == TYPE_COND && sql->col == WHERE_ID);
    bool is_modified = false;

    // 1. WHERE id = x
    if (is_id_cond && sql->op == OP_EQ) {
        Cursor cursor;
        if (!table_find(table, sql->id, &cursor)) {
            LOG_ERR("table_find failed in table_delete_at (OP_EQ)");
            return EXECUTE_NULL;
        }
        void *node = cursor.node;
        uint32_t num_cells = *leaf_node_num_cells(node);

        ExecuteResult res = EXECUTE_NOT_FOUND;
        if (cursor.cell_num < num_cells &&
            *leaf_node_key(node, cursor.cell_num) == sql->id) {
            uint32_t idx = cursor.cell_num;
            if (idx + 1 < num_cells) {
                uint32_t tail = num_cells - idx - 1;
                memmove(leaf_node_key(node, idx), leaf_node_key(node, idx + 1), tail * LEAF_NODE_KEY_SIZE);
                memmove(leaf_node_value(node, idx), leaf_node_value(node, idx + 1), tail * LEAF_NODE_VALUE_SIZE);
            }
            num_cells -= 1;
            *leaf_node_num_cells(node) = num_cells;
            *leaf_node_key(node, num_cells) = 0;
            memset(leaf_node_value(node, num_cells), 0, LEAF_NODE_VALUE_SIZE);
            is_modified = true;
            res = EXECUTE_SUCCESS;
        }
        pager_unpin_page(table->pager, cursor.page_num, is_modified);
        return res;
    }

    // 2. WHERE id >= x hoặc id > x
    if (is_id_cond && (sql->op == OP_GTE || sql->op == OP_GT)) {
        Cursor cursor;
        if (!table_find(table, sql->id, &cursor)) {
            LOG_ERR("table_find failed in table_delete_at (OP_GTE/GT)");
            return EXECUTE_NULL;
        }
        bool found = false;
        void *node = cursor.node;

        while (node != NULL) {
            is_modified = false;
            uint32_t num_cells = *leaf_node_num_cells(node);
            uint32_t start_idx = cursor.cell_num;

            if (sql->op == OP_GT && start_idx < num_cells &&
                *leaf_node_key(node, start_idx) == sql->id) {
                start_idx += 1;
            }

            if (start_idx < num_cells) {
                uint32_t del_count = num_cells - start_idx;
                memset(leaf_node_key(node, start_idx), 0, del_count * LEAF_NODE_KEY_SIZE);
                memset(leaf_node_value(node, start_idx), 0, del_count * LEAF_NODE_VALUE_SIZE);
                *leaf_node_num_cells(node) = start_idx;
                is_modified = true;
                found = true;
            }

            uint32_t next_page = *leaf_node_next_leaf(node);
            pager_unpin_page(table->pager, cursor.page_num, is_modified);
            if (next_page == 0) break;

            cursor.page_num = next_page;
            cursor.cell_num = 0;
            node = pager_fetch_page(table->pager, next_page);
        }

        return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
    }

    // 3. WHERE id <= x hoặc id < x
    if (is_id_cond && (sql->op == OP_LTE || sql->op == OP_LT)) {
        Cursor cursor;
        if (!table_start(table, &cursor)) {
            LOG_ERR("table_start failed in table_delete_at (OP_LTE/LT)");
            return EXECUTE_NULL;
        }
        bool found = false;
        bool done = false;
        void *node = cursor.node;

        while (!done && node != NULL) {
            is_modified = false;
            uint32_t num_cells = *leaf_node_num_cells(node);
            uint32_t del_end = cursor.cell_num;

            while (del_end < num_cells) {
                uint32_t cell_id = *leaf_node_key(node, del_end);
                if ((sql->op == OP_LT  && cell_id >= sql->id) ||
                    (sql->op == OP_LTE && cell_id >  sql->id)) {
                    done = true;
                    break;
                }
                del_end += 1;
            }

            uint32_t del_count = del_end - cursor.cell_num;
            if (del_count > 0) {
                uint32_t remain = num_cells - del_end;
                if (remain > 0) {
                    memmove(leaf_node_key(node, cursor.cell_num), leaf_node_key(node, del_end), remain * LEAF_NODE_KEY_SIZE);
                    memmove(leaf_node_value(node, cursor.cell_num), leaf_node_value(node, del_end), remain * LEAF_NODE_VALUE_SIZE);
                }
                uint32_t new_num = num_cells - del_count;
                memset(leaf_node_key(node, new_num), 0, del_count * LEAF_NODE_KEY_SIZE);
                memset(leaf_node_value(node, new_num), 0, del_count * LEAF_NODE_VALUE_SIZE);
                *leaf_node_num_cells(node) = new_num;
                is_modified = true;
                found = true;
            }

            uint32_t next_page = *leaf_node_next_leaf(node);
            pager_unpin_page(table->pager, cursor.page_num, is_modified);
            if (done || next_page == 0) break;

            cursor.page_num = next_page;
            cursor.cell_num = 0;
            node = pager_fetch_page(table->pager, next_page);
        }

        return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
    }

    // 4. Dạng khoảng trên id: a <= id <= b
    if (sql->type == TYPE_AND &&
        sql->left != NULL && sql->right != NULL &&
        sql->left->type == TYPE_COND && sql->left->col == WHERE_ID &&
        sql->right->type == TYPE_COND && sql->right->col == WHERE_ID) {

        bool has_lower = false, has_upper = false;
        uint32_t lower_id = 0, upper_id = 0;
        CompareOp upper_op = OP_LTE;

        const WhereClause *sides[2] = { sql->left, sql->right };
        for (int k = 0; k < 2; k++) {
            if (sides[k]->op == OP_GTE || sides[k]->op == OP_GT) {
                if (!has_lower || sides[k]->id > lower_id) {
                    has_lower = true;
                    lower_id = sides[k]->id;
                }
            } else if (sides[k]->op == OP_LTE || sides[k]->op == OP_LT) {
                if (!has_upper || sides[k]->id < upper_id) {
                    has_upper = true;
                    upper_id = sides[k]->id;
                    upper_op = sides[k]->op;
                }
            }
        }

        if (has_lower && has_upper) {
            if (lower_id > upper_id) return EXECUTE_NOT_FOUND;

            Cursor cursor;
            if (!table_find(table, lower_id, &cursor)) {
                LOG_ERR("table_find failed in table_delete_at (RANGE)");
                return EXECUTE_NULL;
            }
            bool found = false;
            bool done = false;
            Row row;
            void *node = cursor.node;

            while (!done && node != NULL) {
                is_modified = false;
                uint32_t num_cells = *leaf_node_num_cells(node);
                uint32_t write_idx = cursor.cell_num;
                uint32_t read_idx = cursor.cell_num;

                while (read_idx < num_cells) {
                    uint32_t cell_id = *leaf_node_key(node, read_idx);
                    bool over = (upper_op == OP_LT) ? (cell_id >= upper_id)
                                                    : (cell_id >  upper_id);
                    if (over) {
                        done = true;
                        break;
                    }

                    row.id = cell_id;
                    if (eval_where(sql, &row)) {
                        found = true;
                        is_modified = true;
                    } else {
                        if (write_idx != read_idx) {
                            *leaf_node_key(node, write_idx) = cell_id;
                            memcpy(leaf_node_value(node, write_idx), leaf_node_value(node, read_idx), LEAF_NODE_VALUE_SIZE);
                        }
                        write_idx++;
                    }
                    read_idx++;
                }

                if (is_modified) {
                    uint32_t tail = num_cells - read_idx;
                    if (tail > 0 && write_idx != read_idx) {
                        memmove(leaf_node_key(node, write_idx), leaf_node_key(node, read_idx), tail * LEAF_NODE_KEY_SIZE);
                        memmove(leaf_node_value(node, write_idx), leaf_node_value(node, read_idx), tail * LEAF_NODE_VALUE_SIZE);
                    }
                    uint32_t new_num = write_idx + tail;
                    uint32_t cleared = num_cells - new_num;
                    memset(leaf_node_key(node, new_num), 0, cleared * LEAF_NODE_KEY_SIZE);
                    memset(leaf_node_value(node, new_num), 0, cleared * LEAF_NODE_VALUE_SIZE);
                    *leaf_node_num_cells(node) = new_num;
                }

                uint32_t next_page = *leaf_node_next_leaf(node);
                pager_unpin_page(table->pager, cursor.page_num, is_modified);
                if (done || next_page == 0) break;

                cursor.page_num = next_page;
                cursor.cell_num = 0;
                node = pager_fetch_page(table->pager, next_page);
            }

            return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
        }
    }

    // 5. Full scan
    Cursor cursor;
    if (!table_start(table, &cursor)) {
        LOG_ERR("table_start failed in table_delete_at (SCAN)");
        return EXECUTE_NULL;
    }
    bool found = false;
    Row row;
    void *node = cursor.node;

    while (node != NULL) {
        uint32_t num_cells = *leaf_node_num_cells(node);
        is_modified = false;
        uint32_t write_idx = cursor.cell_num;

        for (uint32_t read_idx = cursor.cell_num; read_idx < num_cells; read_idx++) {
            uint32_t cell_id = *leaf_node_key(node, read_idx);
            deserialize_leaf_value(cell_id, leaf_node_value(node, read_idx), &row);
            if (eval_where(sql, &row)) {
                found = true;
                is_modified = true;
            } else {
                if (write_idx != read_idx) {
                    *leaf_node_key(node, write_idx) = cell_id;
                    memcpy(leaf_node_value(node, write_idx), leaf_node_value(node, read_idx), LEAF_NODE_VALUE_SIZE);
                }
                write_idx++;
            }
        }

        if (is_modified) {
            uint32_t cleared = num_cells - write_idx;
            memset(leaf_node_key(node, write_idx), 0, cleared * LEAF_NODE_KEY_SIZE);
            memset(leaf_node_value(node, write_idx), 0, cleared * LEAF_NODE_VALUE_SIZE);
            *leaf_node_num_cells(node) = write_idx;
        }

        uint32_t next_page = *leaf_node_next_leaf(node);
        pager_unpin_page(table->pager, cursor.page_num, is_modified);
        if (next_page == 0) break;

        cursor.page_num = next_page;
        cursor.cell_num = 0;
        node = pager_fetch_page(table->pager, next_page);
    }

    return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
}

ExecuteResult clear(Table *table) {
    if (table == NULL || table->pager == NULL) return EXECUTE_NULL;
    if(table->pager->in_transaction) return EXECUTE_TX_ALREADY_ACTIVE;
    Pager *pager = table->pager;
    pager_reset_pool(pager);
    void *root_node = pager_new_page(pager, &table->root_page_num);
    if(root_node == NULL){
        LOG_ERR("Allocate root_node failed in clear");
        table->root_node = NULL;
        return EXECUTE_NULL;
    }
    initialize_leaf_node(root_node);
    set_node_root(root_node, true);
    pager_unpin_page(pager, table->root_page_num, true);
    table->root_node = pager_fetch_page(pager, table->root_page_num);
    return EXECUTE_SUCCESS;
}

ExecuteResult table_begin(Table *table){
    if(table == NULL || table->pager == NULL) return EXECUTE_NULL;
    if (table->pager->in_transaction) return EXECUTE_TX_ALREADY_ACTIVE;
    return pager_begin_tx(table->pager) ? EXECUTE_SUCCESS : EXECUTE_TX_FAILED;
}

ExecuteResult table_commit(Table *table) {
    if (table == NULL || table->pager == NULL) return EXECUTE_NULL;
    if (!table->pager->in_transaction) return EXECUTE_NO_ACTIVE_TX;
    return pager_commit_tx(table->pager) ? EXECUTE_SUCCESS : EXECUTE_TX_FAILED;
}

ExecuteResult table_rollback(Table *table) {
    if (table == NULL || table->pager == NULL) return EXECUTE_NULL;
    if (!table->pager->in_transaction) return EXECUTE_NO_ACTIVE_TX;

    if (table->root_node != NULL) {
        pager_unpin_page(table->pager, table->root_page_num, false);
        table->root_node = NULL;
    }

    bool ok = pager_rollback_tx(table->pager);

    table->root_node = pager_fetch_page(table->pager, table->root_page_num);
    if (!ok || table->root_node == NULL) {
        return EXECUTE_TX_FAILED;
    }
    return EXECUTE_SUCCESS;
}
