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
    return table;
}

void db_close(Table *table){
    if(table == NULL) return;
    pager_close(table->pager);
    free(table);
}

void serialize_row(const Row *src, void *dest){
    memcpy((char *)dest + ID_OFFSET, &(src->id), ID_SIZE);
    memcpy((char *)dest + USERNAME_OFFSET, src->username, USERNAME_SIZE);
    memcpy((char *)dest + EMAIL_OFFSET, src->email, EMAIL_SIZE);
}

void deserialize_row(void *src, Row *dest){
    memcpy(&(dest->id), (char *)src + ID_OFFSET, ID_SIZE);
    memcpy(dest->username, (char *)src + USERNAME_OFFSET, USERNAME_SIZE);
    memcpy(dest->email, (char *)src + EMAIL_OFFSET, EMAIL_SIZE);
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

    Cursor *cursor = table_find(table, input->id);
    if(cursor == NULL){
        LOG_ERR("table_find returned NULL in table_insert");
        return EXECUTE_NULL;
    }
    void *node = pager_fetch_page(table->pager, cursor->page_num);
    if(node == NULL){
        LOG_ERR("Fetch page failed in table_insert");
        free(cursor);
        return EXECUTE_NULL;
    }
    uint32_t num_cells = *leaf_node_num_cells(node);

    if (cursor->cell_num < num_cells) {
        uint32_t key_at_index = *leaf_node_key(node, cursor->cell_num);
        if (key_at_index == input->id) {
            pager_unpin_page(table->pager, cursor->page_num, false);
            free(cursor);
            return EXECUTE_DUPLICATE_ID;
        }
    }
    pager_unpin_page(table->pager, cursor->page_num, false);
    leaf_node_insert(cursor, input->id, (Row *)input);
    free(cursor);
    return EXECUTE_SUCCESS;
}

ExecuteResult table_select_at(Table *table, const WhereClause *sql) {
    if (table == NULL || sql == NULL) return EXECUTE_NULL;

    bool is_id_cond = (sql->type == TYPE_COND && sql->col == WHERE_ID);

    // 1. WHERE id = x
    if (is_id_cond && sql->op == OP_EQ) {
        Cursor *cursor = table_find(table, sql->id);
        if(cursor == NULL){
            LOG_ERR("table_find returned NULL in table_select_at (OP_EQ)");
            return EXECUTE_NULL;
        }
        void *node = pager_fetch_page(table->pager, cursor->page_num);
        if(node == NULL){
            LOG_ERR("Fetch page failed in table_select_at (OP_EQ)");
            free(cursor);
            return EXECUTE_NULL;
        }
        uint32_t num_cells = *leaf_node_num_cells(node);

        ExecuteResult res = EXECUTE_NOT_FOUND;
        if (cursor->cell_num < num_cells &&
            *leaf_node_key(node, cursor->cell_num) == sql->id) {
            Row row;
            deserialize_row(leaf_node_value(node, cursor->cell_num), &row);
            Print_Row(&row);
            res = EXECUTE_SUCCESS;
        }
        pager_unpin_page(table->pager, cursor->page_num, false);
        free(cursor);
        return res;
    }

    // 2. WHERE id >= x hoặc id > x
    if (is_id_cond && (sql->op == OP_GTE || sql->op == OP_GT)) {
        Cursor *cursor = table_find(table, sql->id);
        if(cursor == NULL){
            LOG_ERR("table_find returned NULL in table_select_at (OP_GTE/GT)");
            return EXECUTE_NULL;
        }
        bool found = false;
        Row row;

        while (true) {
            void *node = pager_fetch_page(table->pager, cursor->page_num);
            if(node == NULL){
                LOG_ERR("Fetch page failed in table_select_at (OP_GTE/GT)");
                break;
            }
            uint32_t num_cells = *leaf_node_num_cells(node);

            while (cursor->cell_num < num_cells) {
                deserialize_row(leaf_node_value(node, cursor->cell_num), &row);
                if ((sql->op == OP_GTE && row.id >= sql->id) ||
                    (sql->op == OP_GT  && row.id >  sql->id)) {
                    Print_Row(&row);
                    found = true;
                }
                cursor->cell_num += 1;
            }

            uint32_t next_page = *leaf_node_next_leaf(node);
            pager_unpin_page(table->pager, cursor->page_num, false);
            if (next_page == 0) break;

            cursor->page_num = next_page;
            cursor->cell_num = 0;
        }

        free(cursor);
        return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
    }

    // 3. WHERE id <= x hoặc id < x
    if (is_id_cond && (sql->op == OP_LTE || sql->op == OP_LT)) {
        Cursor *cursor = table_start(table);
        if(cursor == NULL){
            LOG_ERR("table_start returned NULL in table_select_at (OP_LTE/LT)");
            return EXECUTE_NULL;
        }
        bool found = false;
        bool done = false;
        Row row;

        while (!done) {
            void *node = pager_fetch_page(table->pager, cursor->page_num);
            if(node == NULL){
                LOG_ERR("Fetch page failed in table_select_at (OP_LTE/LT)");
                break;
            }
            uint32_t num_cells = *leaf_node_num_cells(node);

            while (cursor->cell_num < num_cells) {
                deserialize_row(leaf_node_value(node, cursor->cell_num), &row);

                if ((sql->op == OP_LT  && row.id >= sql->id) ||
                    (sql->op == OP_LTE && row.id >  sql->id)) {
                    done = true;
                    break;
                }

                Print_Row(&row);
                found = true;
                cursor->cell_num += 1;
            }

            uint32_t next_page = *leaf_node_next_leaf(node);
            pager_unpin_page(table->pager, cursor->page_num, false);
            if (done || next_page == 0) break;

            cursor->page_num = next_page;
            cursor->cell_num = 0;
        }

        free(cursor);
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

            Cursor *cursor = table_find(table, lower_id);
            if(cursor == NULL){
                LOG_ERR("table_find returned NULL in table_select_at (RANGE)");
                return EXECUTE_NULL;
            }
            bool found = false;
            bool done = false;
            Row row;

            while (!done) {
                void *node = pager_fetch_page(table->pager, cursor->page_num);
                if(node == NULL){
                    LOG_ERR("Fetch page failed in table_select_at (RANGE)");
                    break;
                }
                uint32_t num_cells = *leaf_node_num_cells(node);

                while (cursor->cell_num < num_cells) {
                    deserialize_row(leaf_node_value(node, cursor->cell_num), &row);

                    bool over = (upper_op == OP_LT) ? (row.id >= upper_id)
                                                    : (row.id >  upper_id);
                    if (over) {
                        done = true;
                        break;
                    }

                    if (eval_where(sql, &row)) {
                        Print_Row(&row);
                        found = true;
                    }

                    cursor->cell_num += 1;
                }
                uint32_t next_page = *leaf_node_next_leaf(node);
                pager_unpin_page(table->pager, cursor->page_num, false);
                if (done || next_page == 0) break;

                cursor->page_num = next_page;
                cursor->cell_num = 0;
            }

            free(cursor);
            return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
        }
    }

    // 5. Full scan
    Cursor *cursor = table_start(table);
    if(cursor == NULL){
        LOG_ERR("table_start returned NULL in table_select_at (SCAN)");
        return EXECUTE_NULL;
    }
    bool found = false;
    Row row;

    while (true) {
        void *node = pager_fetch_page(table->pager, cursor->page_num);
        if(node == NULL){
            LOG_ERR("Fetch page failed in table_select_at (SCAN)");
            break; 
        }
        uint32_t num_cells = *leaf_node_num_cells(node);

        while (cursor->cell_num < num_cells) {
            deserialize_row(leaf_node_value(node, cursor->cell_num), &row);
            if (eval_where(sql, &row)) {
                Print_Row(&row);
                found = true;
            }
            cursor->cell_num += 1;
        }

        uint32_t next_page = *leaf_node_next_leaf(node);
        pager_unpin_page(table->pager, cursor->page_num, false);
        if (next_page == 0) break;

        cursor->page_num = next_page;
        cursor->cell_num = 0;
    }

    free(cursor);
    return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
}

ExecuteResult table_update_at(Table *table, Row *input, const WhereClause *sql) {
    if (table == NULL || input == NULL || sql == NULL) return EXECUTE_NULL;

    bool is_id_cond = (sql->type == TYPE_COND && sql->col == WHERE_ID);
    bool is_modified = false;

    // 1. WHERE id = x
    if (is_id_cond && sql->op == OP_EQ) {
        Cursor *cursor = table_find(table, sql->id);
        if(cursor == NULL){
            LOG_ERR("table_find returned NULL in table_update_at (OP_EQ)");
            return EXECUTE_NULL;
        }
        void *node = pager_fetch_page(table->pager, cursor->page_num);
        if(node == NULL){
            LOG_ERR("Fetch page failed in table_update_at (OP_EQ)");
            free(cursor);
            return EXECUTE_NULL;
        }
        uint32_t num_cells = *leaf_node_num_cells(node);

        ExecuteResult res = EXECUTE_NOT_FOUND;
        if (cursor->cell_num < num_cells &&
            *leaf_node_key(node, cursor->cell_num) == sql->id) {
            is_modified = true;
            Row updated = *input;
            updated.id = sql->id;
            serialize_row(&updated, leaf_node_value(node, cursor->cell_num));
            res = EXECUTE_SUCCESS;
        }
        pager_unpin_page(table->pager, cursor->page_num, is_modified);
        free(cursor);
        return res;
    }

    // 2. WHERE id >= x hoặc id > x
    if (is_id_cond && (sql->op == OP_GTE || sql->op == OP_GT)) {
        Cursor *cursor = table_find(table, sql->id);
        if(cursor == NULL){
            LOG_ERR("table_find returned NULL in table_update_at (OP_GTE/GT)");
            return EXECUTE_NULL;
        }
        bool found = false;
        Row row;

        while (true) {
            void *node = pager_fetch_page(table->pager, cursor->page_num);
            if(node == NULL){
                LOG_ERR("Fetch page failed in table_update_at (OP_GTE/GT)");
                break;
            }
            uint32_t num_cells = *leaf_node_num_cells(node);
            is_modified = false;
            while (cursor->cell_num < num_cells) {
                void *val_ptr = leaf_node_value(node, cursor->cell_num);
                deserialize_row(val_ptr, &row);

                if ((sql->op == OP_GTE && row.id >= sql->id) ||
                    (sql->op == OP_GT  && row.id >  sql->id)) {
                    is_modified = true;
                    Row updated = *input;
                    updated.id = row.id;
                    serialize_row(&updated, val_ptr);
                    found = true;
                }
                cursor->cell_num += 1;
            }

            uint32_t next_page = *leaf_node_next_leaf(node);
            pager_unpin_page(table->pager, cursor->page_num, is_modified);
            if (next_page == 0) break;

            cursor->page_num = next_page;
            cursor->cell_num = 0;
        }

        free(cursor);
        return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
    }

    // 3. WHERE id <= x hoặc id < x
    if (is_id_cond && (sql->op == OP_LTE || sql->op == OP_LT)) {
        Cursor *cursor = table_start(table);
        if(cursor == NULL){
            LOG_ERR("table_start returned NULL in table_update_at (OP_LTE/LT)");
            return EXECUTE_NULL;
        }
        bool found = false;
        bool done = false;
        Row row;

        while (!done) {
            void *node = pager_fetch_page(table->pager, cursor->page_num);
            if(node == NULL){
                LOG_ERR("Fetch page failed in table_update_at (OP_LTE/LT)");
                break;
            }
            uint32_t num_cells = *leaf_node_num_cells(node);
            is_modified = false;

            while (cursor->cell_num < num_cells) {
                void *val_ptr = leaf_node_value(node, cursor->cell_num);
                deserialize_row(val_ptr, &row);

                if ((sql->op == OP_LT  && row.id >= sql->id) ||
                    (sql->op == OP_LTE && row.id >  sql->id)) {
                    done = true;
                    break;
                }
                is_modified = true;
                Row updated = *input;
                updated.id = row.id;
                serialize_row(&updated, val_ptr);
                found = true;
                cursor->cell_num += 1;
            }

            uint32_t next_page = *leaf_node_next_leaf(node);
            pager_unpin_page(table->pager, cursor->page_num, is_modified);

            if(done || next_page == 0) break;

            cursor->page_num = next_page;
            cursor->cell_num = 0;
        }

        free(cursor);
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

            Cursor *cursor = table_find(table, lower_id);
            if(cursor == NULL){
                LOG_ERR("table_find returned NULL in table_update_at (RANGE)");
                return EXECUTE_NULL;
            }
            bool found = false;
            bool done = false;
            Row row;

            while (!done) {
                void *node = pager_fetch_page(table->pager, cursor->page_num);
                if(node == NULL){
                    LOG_ERR("Fetch page failed in table_update_at (RANGE)");
                    break;
                }
                uint32_t num_cells = *leaf_node_num_cells(node);
                is_modified = false;

                while (cursor->cell_num < num_cells) {
                    void *val_ptr = leaf_node_value(node, cursor->cell_num);
                    deserialize_row(val_ptr, &row);

                    bool over = (upper_op == OP_LT) ? (row.id >= upper_id)
                                                    : (row.id >  upper_id);
                    if (over) {
                        done = true;
                        break;
                    }

                    if (eval_where(sql, &row)) {
                        Row updated = *input;
                        updated.id = row.id;
                        is_modified = true;
                        serialize_row(&updated, val_ptr);
                        found = true;
                    }

                    cursor->cell_num += 1;
                }
                uint32_t next_page = *leaf_node_next_leaf(node);
                pager_unpin_page(table->pager, cursor->page_num, is_modified);

                if (done || next_page == 0) break;

                cursor->page_num = next_page;
                cursor->cell_num = 0;
            }

            free(cursor);
            return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
        }
    }

    // 5. Full scan
    Cursor *cursor = table_start(table);
    if(cursor == NULL){
        LOG_ERR("table_start returned NULL in table_update_at (SCAN)");
        return EXECUTE_NULL;
    }
    bool found = false;
    Row row;

    while (true) {
        void *node = pager_fetch_page(table->pager, cursor->page_num);
        if(node == NULL){
            LOG_ERR("Fetch page failed in table_update_at (SCAN)");
            break;
        }
        uint32_t num_cells = *leaf_node_num_cells(node);
        is_modified = false;

        while (cursor->cell_num < num_cells) {
            void *val_ptr = leaf_node_value(node, cursor->cell_num);
            deserialize_row(val_ptr, &row);

            if (eval_where(sql, &row)) {
                Row updated = *input;
                updated.id = row.id;
                is_modified = true;
                serialize_row(&updated, val_ptr);
                found = true;
            }
            cursor->cell_num += 1;
        }

        uint32_t next_page = *leaf_node_next_leaf(node);
        pager_unpin_page(table->pager, cursor->page_num, is_modified);
        if (next_page == 0) break;

        cursor->page_num = next_page;
        cursor->cell_num = 0;
    }

    free(cursor);
    return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
}

ExecuteResult table_delete_at(Table *table, const WhereClause *sql) {
    if (table == NULL || sql == NULL) return EXECUTE_NULL;

    bool is_id_cond = (sql->type == TYPE_COND && sql->col == WHERE_ID);
    bool is_modified = false;

    // 1. WHERE id = x
    if (is_id_cond && sql->op == OP_EQ) {
        Cursor *cursor = table_find(table, sql->id);
        if(cursor == NULL){
            LOG_ERR("table_find returned NULL in table_delete_at (OP_EQ)");
            return EXECUTE_NULL;
        }
        void *node = pager_fetch_page(table->pager, cursor->page_num);
        if(node == NULL){
            LOG_ERR("Fetch page failed in table_delete_at (OP_EQ)");
            free(cursor);
            return EXECUTE_NULL;
        }
        uint32_t num_cells = *leaf_node_num_cells(node);

        ExecuteResult res = EXECUTE_NOT_FOUND;
        if (cursor->cell_num < num_cells &&
            *leaf_node_key(node, cursor->cell_num) == sql->id) {
            uint32_t idx = cursor->cell_num;
            if (idx + 1 < num_cells) {
                memmove(
                    leaf_node_cell(node, idx),
                    leaf_node_cell(node, idx + 1),
                    (num_cells - idx - 1) * LEAF_NODE_CELL_SIZE
                );
            }
            num_cells -= 1;
            *leaf_node_num_cells(node) = num_cells;
            memset(leaf_node_cell(node, num_cells), 0, LEAF_NODE_CELL_SIZE);
            is_modified = true;
            res = EXECUTE_SUCCESS;
        }
        pager_unpin_page(table->pager, cursor->page_num, is_modified);
        free(cursor);
        return res;
    }

    // 2. WHERE id >= x hoặc id > x
    if (is_id_cond && (sql->op == OP_GTE || sql->op == OP_GT)) {
        Cursor *cursor = table_find(table, sql->id);
        if(cursor == NULL){
            LOG_ERR("table_find returned NULL in table_delete_at (OP_GTE/GT)");
            return EXECUTE_NULL;
        }
        bool found = false;
        Row row;

        while (true) {
            void *node = pager_fetch_page(table->pager, cursor->page_num);
            if(node == NULL){
                LOG_ERR("Fetch page failed in table_delete_at (OP_GTE/GT)");
                break;
            }
            is_modified = false;
            uint32_t num_cells = *leaf_node_num_cells(node);

            uint32_t i = cursor->cell_num;
            while (i < num_cells) {
                deserialize_row(leaf_node_value(node, i), &row);
                if ((sql->op == OP_GTE && row.id >= sql->id) ||
                    (sql->op == OP_GT  && row.id >  sql->id)) {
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
                    is_modified = true;
                    found = true;
                } else {
                    i += 1;
                }
            }

            uint32_t next_page = *leaf_node_next_leaf(node);
            pager_unpin_page(table->pager, cursor->page_num, is_modified);
            if (next_page == 0) break;

            cursor->page_num = next_page;
            cursor->cell_num = 0;
        }

        free(cursor);
        return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
    }

    // 3. WHERE id <= x hoặc id < x
    if (is_id_cond && (sql->op == OP_LTE || sql->op == OP_LT)) {
        Cursor *cursor = table_start(table);
        if(cursor == NULL){
            LOG_ERR("table_start returned NULL in table_delete_at (OP_LTE/LT)");
            return EXECUTE_NULL;
        }
        bool found = false;
        bool done = false;
        Row row;

        while (!done) {
            void *node = pager_fetch_page(table->pager, cursor->page_num);
            if(node == NULL){
                LOG_ERR("Fetch page failed in table_delete_at (OP_LTE/LT)");
                break;
            }
            is_modified = false;
            uint32_t num_cells = *leaf_node_num_cells(node);

            uint32_t i = cursor->cell_num;
            while (i < num_cells) {
                deserialize_row(leaf_node_value(node, i), &row);

                if ((sql->op == OP_LT  && row.id >= sql->id) ||
                    (sql->op == OP_LTE && row.id >  sql->id)) {
                    done = true;
                    break;
                }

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
                is_modified = true;
                found = true;
            }
            uint32_t next_page = *leaf_node_next_leaf(node);
            pager_unpin_page(table->pager, cursor->page_num, is_modified);
            if (done || next_page == 0) break;

            cursor->page_num = next_page;
            cursor->cell_num = 0;
        }

        free(cursor);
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

            Cursor *cursor = table_find(table, lower_id);
            if(cursor == NULL){
                LOG_ERR("table_find returned NULL in table_delete_at (RANGE)");
                return EXECUTE_NULL;
            }
            bool found = false;
            bool done = false;
            Row row;

            while (!done) {
                void *node = pager_fetch_page(table->pager, cursor->page_num);
                if(node == NULL){
                    LOG_ERR("Fetch page failed in table_delete_at (RANGE)");
                    break;
                }
                is_modified = false;
                uint32_t num_cells = *leaf_node_num_cells(node);

                uint32_t i = cursor->cell_num;
                while (i < num_cells) {
                    deserialize_row(leaf_node_value(node, i), &row);

                    bool over = (upper_op == OP_LT) ? (row.id >= upper_id)
                                                    : (row.id >  upper_id);
                    if (over) {
                        done = true;
                        break;
                    }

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
                        found = true;
                        is_modified = true;
                    } else {
                        i += 1;
                    }
                }
                uint32_t next_page = *leaf_node_next_leaf(node);
                pager_unpin_page(table->pager, cursor->page_num, is_modified);
                if (done || next_page == 0) break;

                cursor->page_num = next_page;
                cursor->cell_num = 0;
            }

            free(cursor);
            return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
        }
    }

    // 5. Full scan
    Cursor *cursor = table_start(table);
    if(cursor == NULL){
        LOG_ERR("table_start returned NULL in table_delete_at (SCAN)");
        return EXECUTE_NULL;
    }
    bool found = false;
    Row row;

    while (true) {
        void *node = pager_fetch_page(table->pager, cursor->page_num);
        if(node == NULL){
            LOG_ERR("Fetch page failed in table_delete_at (SCAN)");
            break;
        }
        uint32_t num_cells = *leaf_node_num_cells(node);
        is_modified = false;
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
                found = true;
                is_modified = true;
            } else {
                i += 1;
            }
        }
        
        uint32_t next_page = *leaf_node_next_leaf(node);
        pager_unpin_page(table->pager, cursor->page_num, is_modified);
        if (next_page == 0) break;

        cursor->page_num = next_page;
        cursor->cell_num = 0;
    }

    free(cursor);
    return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
}

ExecuteResult clear(Table *table) {
    if (table == NULL || table->pager == NULL) return EXECUTE_NULL;
    Pager *pager = table->pager;
    pager_reset_pool(pager);
    void *root_node = pager_new_page(pager, &table->root_page_num);
    if(root_node == NULL){
        LOG_ERR("Allocate root_node failed in clear");
        return EXECUTE_NULL;
    }
    initialize_leaf_node(root_node);
    set_node_root(root_node, true);
    pager_unpin_page(pager, table->root_page_num, true);
    return EXECUTE_SUCCESS;
}