#include "table.h"
#include "btree.h"

void table_init(Table *table) {
    if (table == NULL) return;
    memset(table, 0, sizeof(Table));
}

void Print_Row(const Row *row) {
    printf("%u %s %s\n", row->id, row->username, row->email);
}

Table *db_open(const char *filename) {
    Pager *pager = pager_open(filename);
    if (pager == NULL) {
        LOG_ERR("pager_open failed in db_open");
        return NULL;
    }
    Table *table = malloc(sizeof(Table));
    if (table == NULL) {
        LOG_ERR("Malloc Table failed in db_open");
        pager_close(pager);
        return NULL;
    }
    table->pager = pager;
    table->root_page_num = 0;
    if (pager->num_pages == 0) {
        void *root_node = pager_new_page(pager, &table->root_page_num);
        if (root_node == NULL) {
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
    if (table->root_node == NULL) {
        LOG_ERR("Pin root_node failed in db_open");
        free(table);
        pager_close(pager);
        return NULL;
    }
    return table;
}

void db_close(Table *table) {
    if (table == NULL) return;
    if (table->root_node != NULL) {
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

/* Xóa del_count phần tử liên tiếp bắt đầu từ idx trên trang lá và cập nhật dead_bytes */
static void leaf_remove_range_slots(void *node, uint32_t idx, uint32_t del_count) {
    uint32_t num_cells = *leaf_node_num_cells(node);
    if (del_count == 0 || idx >= num_cells) return;
    if (idx + del_count > num_cells) del_count = num_cells - idx;

    uint32_t *keys = leaf_node_keys(node);
    uint16_t *old_offsets = leaf_node_offsets(node);

    uint32_t added_dead = 0;
    for (uint32_t i = 0; i < del_count; i++) {
        added_dead += leaf_packed_payload_len((const uint8_t *)node + old_offsets[idx + i]);
    }

    uint32_t new_num = num_cells - del_count;
    uint32_t tail = num_cells - (idx + del_count);

    /* 1. Dịch mảng keys[] sang trái */
    if (tail > 0) {
        memmove(keys + idx, keys + idx + del_count, tail * LEAF_NODE_KEY_SIZE);
    }

    /* 2. Vì num_cells giảm, mảng offsets[] dịch sang trái del_count * 4 bytes */
    uint16_t *new_offsets = (uint16_t *)((uint8_t *)node + LEAF_NODE_KEYS_OFFSET +
                                         (size_t)new_num * LEAF_NODE_KEY_SIZE);
    if (idx > 0) {
        memmove(new_offsets, old_offsets, idx * LEAF_NODE_OFFSET_SIZE);
    }
    if (tail > 0) {
        memmove(new_offsets + idx, old_offsets + idx + del_count, tail * LEAF_NODE_OFFSET_SIZE);
    }

    *leaf_node_num_cells(node) = new_num;
    *leaf_node_dead_bytes(node) = (uint16_t)(*leaf_node_dead_bytes(node) + added_dead);
}

/* Cập nhật 1 cell tại idx; trả về true nếu xong tại trang hiện tại, false nếu đã split trang */
static bool leaf_update_cell(Table *table, Cursor *cursor, void *node, uint32_t idx,
                             const Row *input, uint8_t new_ulen, uint8_t new_elen, uint16_t new_len) {
    uint8_t *old_ptr = (uint8_t *)leaf_node_value(node, idx);
    uint16_t old_len = leaf_packed_payload_len(old_ptr);

    /* Trường hợp 1: Dữ liệu mới ngắn hơn hoặc bằng ô cũ -> ghi đè tại chỗ */
    if (new_len <= old_len) {
        serialize_leaf_raw(input, new_ulen, new_elen, old_ptr);
        *leaf_node_dead_bytes(node) = (uint16_t)(*leaf_node_dead_bytes(node) + (old_len - new_len));
        return true;
    }

    /* Trường hợp 2a: Dữ liệu mới dài hơn nhưng khoảng trống liền mạch ở giữa vẫn đủ */
    if (leaf_node_contiguous_free(node) >= new_len) {
        uint16_t new_start = (uint16_t)(*leaf_node_data_start(node) - new_len);
        serialize_leaf_raw(input, new_ulen, new_elen, (uint8_t *)node + new_start);
        *leaf_node_data_start(node) = new_start;
        leaf_node_offsets(node)[idx] = new_start;
        *leaf_node_dead_bytes(node) = (uint16_t)(*leaf_node_dead_bytes(node) + old_len);
        return true;
    }

    /* Trường hợp 2b: Khoảng trống + rác chết + ô cũ đủ chứa -> dồn mảnh trừ ô idx rồi ghi mới */
    uint32_t reclaimable = leaf_node_contiguous_free(node) +
                           (uint32_t)(*leaf_node_dead_bytes(node)) +
                           (uint32_t)old_len;
    if (reclaimable >= new_len) {
        uint32_t num_cells = *leaf_node_num_cells(node);
        uint16_t *offsets = leaf_node_offsets(node);
        uint8_t tmp[PAGE_SIZE];
        uint16_t write_pos = PAGE_SIZE;

        for (uint32_t i = 0; i < num_cells; i++) {
            if (i == idx) continue;
            const uint8_t *src = (const uint8_t *)node + offsets[i];
            uint16_t plen = leaf_packed_payload_len(src);
            write_pos = (uint16_t)(write_pos - plen);
            memcpy(tmp + write_pos, src, plen);
            offsets[i] = write_pos;
        }
        write_pos = (uint16_t)(write_pos - new_len);
        serialize_leaf_raw(input, new_ulen, new_elen, tmp + write_pos);
        offsets[idx] = write_pos;

        memcpy((uint8_t *)node + write_pos, tmp + write_pos, PAGE_SIZE - write_pos);
        *leaf_node_data_start(node) = write_pos;
        *leaf_node_dead_bytes(node) = 0;
        return true;
    }

    /* Trường hợp 3: Trang hết sạch chỗ kể cả sau khi dồn mảnh -> tách trực tiếp tại chỗ */
    uint32_t num_cells = *leaf_node_num_cells(node);
    uint32_t old_max = *leaf_node_key(node, num_cells - 1);

    uint32_t new_page_num;
    void *new_node = pager_new_page(table->pager, &new_page_num);
    if (new_node == NULL) {
        LOG_ERR("Allocate new_node failed in leaf_update_cell");
        pager_unpin_page(table->pager, cursor->page_num, false);
        cursor->node = NULL;
        return false;
    }

    initialize_leaf_node(new_node);
    *node_parent(new_node) = *node_parent(node);
    *leaf_node_next_leaf(new_node) = *leaf_node_next_leaf(node);
    *leaf_node_next_leaf(node) = new_page_num;

    uint8_t old_copy[PAGE_SIZE];
    memcpy(old_copy, node, PAGE_SIZE);

    const uint32_t *old_keys = leaf_node_keys(old_copy);
    const uint16_t *old_offsets = leaf_node_offsets(old_copy);

    uint16_t plen[LEAF_NODE_MAX_CELLS];
    uint32_t total_bytes = 0;
    for (uint32_t i = 0; i < num_cells; i++) {
        plen[i] = (i == idx) ? new_len : leaf_packed_payload_len(old_copy + old_offsets[i]);
        total_bytes += LEAF_NODE_SLOT_OVERHEAD + (uint32_t)plen[i];
    }

    /* Chia điểm cắt theo ~50% dung lượng byte thực tế */
    uint32_t acc_bytes = 0;
    uint32_t half_bytes = total_bytes / 2;
    uint32_t left_count = 1;
    for (uint32_t i = 0; i < num_cells - 1; i++) {
        acc_bytes += LEAF_NODE_SLOT_OVERHEAD + (uint32_t)plen[i];
        left_count = i + 1;
        if (acc_bytes >= half_bytes) break;
    }
    uint32_t right_count = num_cells - left_count;

    /* Đóng gói lại trang trái (node) */
    *leaf_node_num_cells(node) = left_count;
    uint32_t *l_keys = leaf_node_keys(node);
    uint16_t *l_offs = leaf_node_offsets(node);
    uint16_t l_pos = PAGE_SIZE;
    for (uint32_t i = 0; i < left_count; i++) {
        l_pos = (uint16_t)(l_pos - plen[i]);
        if (i == idx) {
            serialize_leaf_raw(input, new_ulen, new_elen, (uint8_t *)node + l_pos);
        } else {
            memcpy((uint8_t *)node + l_pos, old_copy + old_offsets[i], plen[i]);
        }
        l_keys[i] = old_keys[i];
        l_offs[i] = l_pos;
    }
    *leaf_node_data_start(node) = l_pos;
    *leaf_node_dead_bytes(node) = 0;

    /* Đóng gói trang phải (new_node) */
    *leaf_node_num_cells(new_node) = right_count;
    uint32_t *r_keys = leaf_node_keys(new_node);
    uint16_t *r_offs = leaf_node_offsets(new_node);
    uint16_t r_pos = PAGE_SIZE;
    for (uint32_t i = 0; i < right_count; i++) {
        uint32_t g = left_count + i;
        r_pos = (uint16_t)(r_pos - plen[g]);
        if (g == idx) {
            serialize_leaf_raw(input, new_ulen, new_elen, (uint8_t *)new_node + r_pos);
        } else {
            memcpy((uint8_t *)new_node + r_pos, old_copy + old_offsets[g], plen[g]);
        }
        r_keys[i] = old_keys[g];
        r_offs[i] = r_pos;
    }
    *leaf_node_data_start(new_node) = r_pos;
    *leaf_node_dead_bytes(new_node) = 0;

    bool was_root = is_node_root(node);
    uint32_t parent_page_num = *node_parent(node);
    uint32_t new_max = *leaf_node_key(node, left_count - 1);

    pager_unpin_page(table->pager, cursor->page_num, true);
    pager_unpin_page(table->pager, new_page_num, true);
    cursor->node = NULL;

    if (was_root) {
        create_new_root(table, new_page_num);
    } else {
        if (new_max != old_max) {
            void *parent = pager_fetch_page(table->pager, parent_page_num);
            if (parent == NULL) {
                LOG_ERR("Fetch parent page failed in leaf_update_cell");
                return false;
            }
            internal_node_key_update(parent, old_max, new_max);
            pager_unpin_page(table->pager, parent_page_num, true);
        }
        internal_node_insert(table, parent_page_num, new_page_num);
    }
    return false;
}

ExecuteResult table_update_at(Table *table, Row *input, const WhereClause *sql) {
    if (table == NULL || input == NULL || sql == NULL) return EXECUTE_NULL;

    /* Tính kích thước payload mới 1 lần duy nhất cho toàn bộ lệnh UPDATE */
    uint8_t new_ulen = bounded_str_len(input->username, USERNAME_SIZE - 1);
    uint8_t new_elen = bounded_str_len(input->email, EMAIL_SIZE - 1);
    uint16_t new_len = (uint16_t)(2u + new_ulen + new_elen);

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
            if (leaf_update_cell(table, &cursor, node, cursor.cell_num, input, new_ulen, new_elen, new_len)) {
                is_modified = true;
            }
            res = EXECUTE_SUCCESS;
        }
        if (cursor.node != NULL) {
            pager_unpin_page(table->pager, cursor.page_num, is_modified);
        }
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
        void *node = cursor.node;

        while (node != NULL) {
            uint32_t num_cells = *leaf_node_num_cells(node);
            is_modified = false;

            if (sql->op == OP_GT && cursor.cell_num < num_cells &&
                *leaf_node_key(node, cursor.cell_num) == sql->id) {
                cursor.cell_num += 1;
            }

            bool split_happened = false;
            while (cursor.cell_num < num_cells) {
                uint32_t cell_id = *leaf_node_key(node, cursor.cell_num);
                found = true;
                if (!leaf_update_cell(table, &cursor, node, cursor.cell_num, input, new_ulen, new_elen, new_len)) {
                    split_happened = true;
                    if (!table_find(table, cell_id, &cursor)) return EXECUTE_SUCCESS;
                    node = cursor.node;
                    if (cursor.cell_num < *leaf_node_num_cells(node) &&
                        *leaf_node_key(node, cursor.cell_num) == cell_id) {
                        cursor.cell_num += 1;
                    }
                    break;
                }
                is_modified = true;
                cursor.cell_num += 1;
            }
            if (split_happened) continue;

            uint32_t next_page = *leaf_node_next_leaf(node);
            pager_unpin_page(table->pager, cursor.page_num, is_modified);
            if (next_page == 0) break;

            cursor.page_num = next_page;
            cursor.cell_num = 0;
            node = pager_fetch_page(table->pager, next_page);
            cursor.node = node;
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
        void *node = cursor.node;

        while (!done && node != NULL) {
            uint32_t num_cells = *leaf_node_num_cells(node);
            is_modified = false;
            bool split_happened = false;

            while (cursor.cell_num < num_cells) {
                uint32_t cell_id = *leaf_node_key(node, cursor.cell_num);

                if ((sql->op == OP_LT  && cell_id >= sql->id) ||
                    (sql->op == OP_LTE && cell_id >  sql->id)) {
                    done = true;
                    break;
                }
                found = true;
                if (!leaf_update_cell(table, &cursor, node, cursor.cell_num, input, new_ulen, new_elen, new_len)) {
                    split_happened = true;
                    if (!table_find(table, cell_id, &cursor)) return EXECUTE_SUCCESS;
                    node = cursor.node;
                    if (cursor.cell_num < *leaf_node_num_cells(node) &&
                        *leaf_node_key(node, cursor.cell_num) == cell_id) {
                        cursor.cell_num += 1;
                    }
                    break;
                }
                is_modified = true;
                cursor.cell_num += 1;
            }
            if (split_happened) continue;

            uint32_t next_page = *leaf_node_next_leaf(node);
            pager_unpin_page(table->pager, cursor.page_num, is_modified);

            if (done || next_page == 0) break;

            cursor.page_num = next_page;
            cursor.cell_num = 0;
            node = pager_fetch_page(table->pager, next_page);
            cursor.node = node;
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
            void *node = cursor.node;

            while (!done && node != NULL) {
                uint32_t num_cells = *leaf_node_num_cells(node);
                is_modified = false;
                bool split_happened = false;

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
                        found = true;
                        if (!leaf_update_cell(table, &cursor, node, cursor.cell_num, input, new_ulen, new_elen, new_len)) {
                            split_happened = true;
                            if (!table_find(table, cell_id, &cursor)) return EXECUTE_SUCCESS;
                            node = cursor.node;
                            if (cursor.cell_num < *leaf_node_num_cells(node) &&
                                *leaf_node_key(node, cursor.cell_num) == cell_id) {
                                cursor.cell_num += 1;
                            }
                            break;
                        }
                        is_modified = true;
                    }

                    cursor.cell_num += 1;
                }
                if (split_happened) continue;

                uint32_t next_page = *leaf_node_next_leaf(node);
                pager_unpin_page(table->pager, cursor.page_num, is_modified);

                if (done || next_page == 0) break;

                cursor.page_num = next_page;
                cursor.cell_num = 0;
                node = pager_fetch_page(table->pager, next_page);
                cursor.node = node;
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
        bool split_happened = false;

        while (cursor.cell_num < num_cells) {
            void *val_ptr = leaf_node_value(node, cursor.cell_num);
            uint32_t cell_id = *leaf_node_key(node, cursor.cell_num);
            deserialize_leaf_value(cell_id, val_ptr, &row);

            if (eval_where(sql, &row)) {
                found = true;
                if (!leaf_update_cell(table, &cursor, node, cursor.cell_num, input, new_ulen, new_elen, new_len)) {
                    split_happened = true;
                    if (!table_find(table, cell_id, &cursor)) return EXECUTE_SUCCESS;
                    node = cursor.node;
                    if (cursor.cell_num < *leaf_node_num_cells(node) &&
                        *leaf_node_key(node, cursor.cell_num) == cell_id) {
                        cursor.cell_num += 1;
                    }
                    break;
                }
                is_modified = true;
            }
            cursor.cell_num += 1;
        }
        if (split_happened) continue;

        uint32_t next_page = *leaf_node_next_leaf(node);
        pager_unpin_page(table->pager, cursor.page_num, is_modified);
        if (next_page == 0) break;

        cursor.page_num = next_page;
        cursor.cell_num = 0;
        node = pager_fetch_page(table->pager, next_page);
        cursor.node = node;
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
            leaf_remove_range_slots(node, cursor.cell_num, 1);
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
                leaf_remove_range_slots(node, start_idx, num_cells - start_idx);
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
                leaf_remove_range_slots(node, cursor.cell_num, del_count);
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
                uint32_t *keys = leaf_node_keys(node);
                uint16_t *old_offsets = leaf_node_offsets(node);
                uint32_t write_idx = cursor.cell_num;
                uint32_t read_idx = cursor.cell_num;
                uint32_t added_dead = 0;

                while (read_idx < num_cells) {
                    uint32_t cell_id = keys[read_idx];
                    bool over = (upper_op == OP_LT) ? (cell_id >= upper_id)
                                                    : (cell_id >  upper_id);
                    if (over) {
                        done = true;
                        break;
                    }

                    uint16_t off = old_offsets[read_idx];
                    deserialize_leaf_value(cell_id, (uint8_t *)node + off, &row);
                    if (eval_where(sql, &row)) {
                        added_dead += leaf_packed_payload_len((uint8_t *)node + off);
                        found = true;
                        is_modified = true;
                    } else {
                        if (write_idx != read_idx) {
                            keys[write_idx] = cell_id;
                            old_offsets[write_idx] = off;
                        }
                        write_idx++;
                    }
                    read_idx++;
                }

                if (is_modified) {
                    uint32_t tail = num_cells - read_idx;
                    if (tail > 0 && write_idx != read_idx) {
                        memmove(keys + write_idx, keys + read_idx, tail * LEAF_NODE_KEY_SIZE);
                        memmove(old_offsets + write_idx, old_offsets + read_idx, tail * LEAF_NODE_OFFSET_SIZE);
                    }
                    uint32_t new_num = write_idx + tail;
                    uint16_t *new_offsets = (uint16_t *)((uint8_t *)node + LEAF_NODE_KEYS_OFFSET +
                                                         (size_t)new_num * LEAF_NODE_KEY_SIZE);
                    if (new_num > 0) {
                        memmove(new_offsets, old_offsets, new_num * LEAF_NODE_OFFSET_SIZE);
                    }
                    *leaf_node_num_cells(node) = new_num;
                    *leaf_node_dead_bytes(node) = (uint16_t)(*leaf_node_dead_bytes(node) + added_dead);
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
        uint32_t *keys = leaf_node_keys(node);
        uint16_t *old_offsets = leaf_node_offsets(node);
        is_modified = false;
        uint32_t write_idx = cursor.cell_num;
        uint32_t added_dead = 0;

        for (uint32_t read_idx = cursor.cell_num; read_idx < num_cells; read_idx++) {
            uint32_t cell_id = keys[read_idx];
            uint16_t off = old_offsets[read_idx];
            deserialize_leaf_value(cell_id, (uint8_t *)node + off, &row);
            if (eval_where(sql, &row)) {
                added_dead += leaf_packed_payload_len((uint8_t *)node + off);
                found = true;
                is_modified = true;
            } else {
                if (write_idx != read_idx) {
                    keys[write_idx] = cell_id;
                    old_offsets[write_idx] = off;
                }
                write_idx++;
            }
        }

        if (is_modified) {
            uint16_t *new_offsets = (uint16_t *)((uint8_t *)node + LEAF_NODE_KEYS_OFFSET +
                                                 (size_t)write_idx * LEAF_NODE_KEY_SIZE);
            if (write_idx > 0) {
                memmove(new_offsets, old_offsets, write_idx * LEAF_NODE_OFFSET_SIZE);
            }
            *leaf_node_num_cells(node) = write_idx;
            *leaf_node_dead_bytes(node) = (uint16_t)(*leaf_node_dead_bytes(node) + added_dead);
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
    if (table->pager->in_transaction) return EXECUTE_TX_ALREADY_ACTIVE;
    Pager *pager = table->pager;
    pager_reset_pool(pager);
    void *root_node = pager_new_page(pager, &table->root_page_num);
    if (root_node == NULL) {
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

ExecuteResult table_begin(Table *table) {
    if (table == NULL || table->pager == NULL) return EXECUTE_NULL;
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