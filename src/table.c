#include "table.h"
#include "btree.h"

void table_init(Table *tiny_db){
    if(tiny_db == NULL) return;
    memset(tiny_db, 0, sizeof(Table));
}

void Print_Row(const Row *row){
    printf("%u %s %s\n", row->id, row->username, row->email);
}

Table *db_open(const char *filename){
    Pager *pager = pager_open(filename);
    if(pager == NULL) return NULL;
    Table *table = malloc(sizeof(Table));
    if(table == NULL){
        perror("Cannot allocate memory for table");
        pager_close(pager);
        return NULL;
    }
    table->pager = pager;
    table->root_page_num = 0;
    if(pager->file_length == 0){
        void *root_node = pager_get_pages(pager, 0);
        initialize_leaf_node(root_node);
        set_node_root(root_node, true);
    }
    return table;
}

void *row_slot(Table *table, uint32_t row_num){
    uint32_t page_num = row_num / ROWS_PER_PAGE; // 0..19 -> page 0, 20...39 -> page 1
    void *page = pager_get_pages(table->pager, page_num);
    uint32_t row_offset = row_num % ROWS_PER_PAGE;
    uint32_t byte_offset = row_offset * ROW_SIZE;
    return (char *)page + byte_offset;
}

void db_close(Table *table){
    if(table == NULL) return;
    Pager *pager = table->pager;
    for(uint32_t i = 0;i<pager->num_pages;i++){
        if(pager->pages[i] == NULL) continue;
        pager_flush(pager, i, PAGE_SIZE);
        free(pager->pages[i]);
        pager->pages[i] = NULL;
    }
    if(close(pager->file_descriptor) < 0){
        perror("Error closing db file");
    }
    free(pager);
    free(table);
}

void serialize_row(const Row *src, void *dest){ // read Row then copy it to dest
    memcpy((char *)dest + ID_OFFSET, &(src->id), ID_SIZE);
    memcpy((char *)dest + USERNAME_OFFSET, src->username, USERNAME_SIZE);
    memcpy((char *)dest + EMAIL_OFFSET, src->email, EMAIL_SIZE);
}

void deserialize_row(void *src, Row *dest){ // read src then copy it to Row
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

ExecuteResult table_insert(Table *tiny_db, const Row *input) {
    if (tiny_db == NULL || input == NULL) return EXECUTE_NULL;

    Cursor *cursor = table_find(tiny_db, input->id);
    void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
    uint32_t num_cells = *leaf_node_num_cells(node);

    if (cursor->cell_num < num_cells) {
        uint32_t key_at_index = *leaf_node_key(node, cursor->cell_num);
        if (key_at_index == input->id) {
            free(cursor);
            return EXECUTE_DUPLICATE_ID;
        }
    }

    leaf_node_insert(cursor, input->id, (Row *)input);
    free(cursor);
    return EXECUTE_SUCCESS;
}

ExecuteResult table_select_at(Table *tiny_db, const WhereClause *sql) {
    if (tiny_db == NULL || sql == NULL) return EXECUTE_NULL;

    bool is_id_cond = (sql->type == TYPE_COND && sql->col == WHERE_ID);

    // 1. WHERE id = x: nhảy thẳng tới key x, chỉ kiểm tra đúng vị trí tìm được
    if (is_id_cond && sql->op == OP_EQ) {
        Cursor *cursor = table_find(tiny_db, sql->id);
        void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
        uint32_t num_cells = *leaf_node_num_cells(node);

        ExecuteResult res = EXECUTE_NOT_FOUND;
        if (cursor->cell_num < num_cells &&
            *leaf_node_key(node, cursor->cell_num) == sql->id) {
            Row row;
            deserialize_row(leaf_node_value(node, cursor->cell_num), &row);
            Print_Row(&row);
            res = EXECUTE_SUCCESS;
        }
        free(cursor);
        return res;
    }

    // 2. WHERE id >= x hoặc id > x: xác định điểm bắt đầu bằng table_find(x), đi tới hết các leaf
    if (is_id_cond && (sql->op == OP_GTE || sql->op == OP_GT)) {
        Cursor *cursor = table_find(tiny_db, sql->id);
        bool found = false;
        Row row;

        while (true) {
            void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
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
            if (next_page == 0) break;

            cursor->page_num = next_page;
            cursor->cell_num = 0;
        }

        free(cursor);
        return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
    }

    // 3. WHERE id <= x hoặc id < x: bắt đầu từ đầu bảng, gặp id vượt cận trên thì dừng hẳn
    if (is_id_cond && (sql->op == OP_LTE || sql->op == OP_LT)) {
        Cursor *cursor = table_start(tiny_db);
        bool found = false;
        bool done = false;
        Row row;

        while (!done) {
            void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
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

            if (done) break;

            uint32_t next_page = *leaf_node_next_leaf(node);
            if (next_page == 0) break;

            cursor->page_num = next_page;
            cursor->cell_num = 0;
        }

        free(cursor);
        return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
    }

    // 4. Dạng khoảng trên id: a <= id <= b (TYPE_AND với 2 nhánh đều là điều kiện trên WHERE_ID)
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

            Cursor *cursor = table_find(tiny_db, lower_id);
            bool found = false;
            bool done = false;
            Row row;

            while (!done) {
                void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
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

                if (done) break;

                uint32_t next_page = *leaf_node_next_leaf(node);
                if (next_page == 0) break;

                cursor->page_num = next_page;
                cursor->cell_num = 0;
            }

            free(cursor);
            return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
        }
    }

    // 5. Còn lại: SELECT * (WHERE_NONE), id != x, lọc theo username/email, hoặc AND/OR khác
    Cursor *cursor = table_start(tiny_db);
    bool found = false;
    Row row;

    while (true) {
        void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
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
        if (next_page == 0) break;

        cursor->page_num = next_page;
        cursor->cell_num = 0;
    }

    free(cursor);
    return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
}

ExecuteResult table_update_at(Table *tiny_db, Row *input, const WhereClause *sql) {
    if (tiny_db == NULL || input == NULL || sql == NULL) return EXECUTE_NULL;

    bool is_id_cond = (sql->type == TYPE_COND && sql->col == WHERE_ID);

    // 1. WHERE id = x: nhảy thẳng tới key x, cập nhật đúng 1 ô rồi thoát
    if (is_id_cond && sql->op == OP_EQ) {
        Cursor *cursor = table_find(tiny_db, sql->id);
        void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
        uint32_t num_cells = *leaf_node_num_cells(node);

        ExecuteResult res = EXECUTE_NOT_FOUND;
        if (cursor->cell_num < num_cells &&
            *leaf_node_key(node, cursor->cell_num) == sql->id) {
            Row updated = *input;
            updated.id = sql->id;
            serialize_row(&updated, leaf_node_value(node, cursor->cell_num));
            res = EXECUTE_SUCCESS;
        }
        free(cursor);
        return res;
    }

    // 2. WHERE id >= x hoặc id > x: bắt đầu từ table_find(x), đi tới hết các leaf
    if (is_id_cond && (sql->op == OP_GTE || sql->op == OP_GT)) {
        Cursor *cursor = table_find(tiny_db, sql->id);
        bool found = false;
        Row row;

        while (true) {
            void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
            uint32_t num_cells = *leaf_node_num_cells(node);

            while (cursor->cell_num < num_cells) {
                void *val_ptr = leaf_node_value(node, cursor->cell_num);
                deserialize_row(val_ptr, &row);

                if ((sql->op == OP_GTE && row.id >= sql->id) ||
                    (sql->op == OP_GT  && row.id >  sql->id)) {
                    Row updated = *input;
                    updated.id = row.id;
                    serialize_row(&updated, val_ptr);
                    found = true;
                }
                cursor->cell_num += 1;
            }

            uint32_t next_page = *leaf_node_next_leaf(node);
            if (next_page == 0) break;

            cursor->page_num = next_page;
            cursor->cell_num = 0;
        }

        free(cursor);
        return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
    }

    // 3. WHERE id <= x hoặc id < x: bắt đầu từ đầu bảng, gặp id vượt cận trên thì dừng hẳn
    if (is_id_cond && (sql->op == OP_LTE || sql->op == OP_LT)) {
        Cursor *cursor = table_start(tiny_db);
        bool found = false;
        bool done = false;
        Row row;

        while (!done) {
            void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
            uint32_t num_cells = *leaf_node_num_cells(node);

            while (cursor->cell_num < num_cells) {
                void *val_ptr = leaf_node_value(node, cursor->cell_num);
                deserialize_row(val_ptr, &row);

                if ((sql->op == OP_LT  && row.id >= sql->id) ||
                    (sql->op == OP_LTE && row.id >  sql->id)) {
                    done = true;
                    break;
                }

                Row updated = *input;
                updated.id = row.id;
                serialize_row(&updated, val_ptr);
                found = true;
                cursor->cell_num += 1;
            }

            if (done) break;

            uint32_t next_page = *leaf_node_next_leaf(node);
            if (next_page == 0) break;

            cursor->page_num = next_page;
            cursor->cell_num = 0;
        }

        free(cursor);
        return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
    }

    // 4. Dạng khoảng trên id: a <= id <= b (TYPE_AND với 2 nhánh đều là điều kiện trên WHERE_ID)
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

            Cursor *cursor = table_find(tiny_db, lower_id);
            bool found = false;
            bool done = false;
            Row row;

            while (!done) {
                void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
                uint32_t num_cells = *leaf_node_num_cells(node);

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
                        serialize_row(&updated, val_ptr);
                        found = true;
                    }

                    cursor->cell_num += 1;
                }

                if (done) break;

                uint32_t next_page = *leaf_node_next_leaf(node);
                if (next_page == 0) break;

                cursor->page_num = next_page;
                cursor->cell_num = 0;
            }

            free(cursor);
            return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
        }
    }

    // 5. Còn lại: WHERE_NONE, id != x, lọc theo username/email, hoặc AND/OR khác
    Cursor *cursor = table_start(tiny_db);
    bool found = false;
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
                found = true;
            }
            cursor->cell_num += 1;
        }

        uint32_t next_page = *leaf_node_next_leaf(node);
        if (next_page == 0) break;

        cursor->page_num = next_page;
        cursor->cell_num = 0;
    }

    free(cursor);
    return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
}

ExecuteResult table_delete_at(Table *tiny_db, const WhereClause *sql) {
    if (tiny_db == NULL || sql == NULL) return EXECUTE_NULL;

    bool is_id_cond = (sql->type == TYPE_COND && sql->col == WHERE_ID);

    // 1. WHERE id = x: nhảy thẳng tới key x, xóa đúng 1 ô rồi thoát
    if (is_id_cond && sql->op == OP_EQ) {
        Cursor *cursor = table_find(tiny_db, sql->id);
        void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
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
            res = EXECUTE_SUCCESS;
        }
        free(cursor);
        return res;
    }

    // 2. WHERE id >= x hoặc id > x: bắt đầu từ table_find(x), đi tới hết các leaf
    if (is_id_cond && (sql->op == OP_GTE || sql->op == OP_GT)) {
        Cursor *cursor = table_find(tiny_db, sql->id);
        bool found = false;
        Row row;

        while (true) {
            void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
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
                    found = true;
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
        return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
    }

    // 3. WHERE id <= x hoặc id < x: bắt đầu từ đầu bảng, gặp id vượt cận trên thì dừng hẳn
    if (is_id_cond && (sql->op == OP_LTE || sql->op == OP_LT)) {
        Cursor *cursor = table_start(tiny_db);
        bool found = false;
        bool done = false;
        Row row;

        while (!done) {
            void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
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
                found = true;
            }

            if (done) break;

            uint32_t next_page = *leaf_node_next_leaf(node);
            if (next_page == 0) break;

            cursor->page_num = next_page;
            cursor->cell_num = 0;
        }

        free(cursor);
        return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
    }

    // 4. Dạng khoảng trên id: a <= id <= b (TYPE_AND với 2 nhánh đều là điều kiện trên WHERE_ID)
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

            Cursor *cursor = table_find(tiny_db, lower_id);
            bool found = false;
            bool done = false;
            Row row;

            while (!done) {
                void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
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
                    } else {
                        i += 1;
                    }
                }

                if (done) break;

                uint32_t next_page = *leaf_node_next_leaf(node);
                if (next_page == 0) break;

                cursor->page_num = next_page;
                cursor->cell_num = 0;
            }

            free(cursor);
            return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
        }
    }

    // 5. Còn lại: WHERE_NONE, id != x, lọc theo username/email, hoặc AND/OR khác
    Cursor *cursor = table_start(tiny_db);
    bool found = false;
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
                found = true;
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
    return found ? EXECUTE_SUCCESS : EXECUTE_NOT_FOUND;
}

ExecuteResult clear(Table *tiny_db) {
    if (tiny_db == NULL || tiny_db->pager == NULL) return EXECUTE_NULL;

    Pager *pager = tiny_db->pager;
    uint32_t root_page = tiny_db->root_page_num;

    for (uint32_t i = 0; i < TABLE_MAX_PAGES; i++) {
        if (i == root_page) continue;
        if (pager->pages[i] != NULL) {
            free(pager->pages[i]);
            pager->pages[i] = NULL;
        }
    }

    void *root = pager_get_pages(pager, root_page);
    if (root == NULL) return EXECUTE_NULL;

    memset(root, 0, PAGE_SIZE);
    initialize_leaf_node(root);
    set_node_root(root, true);
    pager->num_pages = 1;

    return EXECUTE_SUCCESS;
}