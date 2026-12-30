#include "btree.h"
#include "table.h"

uint32_t get_node_max_key(Table *table, void *node) {
    if (node == NULL) {
        LOG_ERR("get_node_max_key received NULL node");
        return 0;
    }
    switch (get_node_type(node)) {
        case NODE_INTERNAL: {
            uint32_t num_keys = *internal_node_num_cells(node);
            uint32_t right_child_page = *internal_node_child(node, num_keys);
            void *right_child = pager_fetch_page(table->pager, right_child_page);
            if (right_child == NULL) {
                LOG_ERR("Fetch right_child page failed in get_node_max_key");
                return 0;
            }
            uint32_t max_key = get_node_max_key(table, right_child);
            pager_unpin_page(table->pager, right_child_page, false);
            return max_key;
        }
        case NODE_LEAF: {
            uint32_t num_cells = *leaf_node_num_cells(node);
            if (num_cells == 0) {
                LOG_ERR("Empty leaf node in get_node_max_key");
                return 0;
            }
            return *leaf_node_key(node, num_cells - 1);
        }
    }
    return 0;
}

void initialize_leaf_node(void *node) {
    set_node_type(node, NODE_LEAF);
    set_node_root(node, 0);
    *leaf_node_num_cells(node) = 0;
    *leaf_node_next_leaf(node) = 0;
    *leaf_node_data_start(node) = PAGE_SIZE;
    *leaf_node_dead_bytes(node) = 0;
}

void leaf_node_compact(void *node){
    uint32_t num_cells = *leaf_node_num_cells(node);
    uint16_t *offsets = leaf_node_offsets(node);
    uint8_t tmp[PAGE_SIZE];
    uint16_t write_pos = PAGE_SIZE;

    for(uint32_t i = 0; i < num_cells; i++){
        const uint8_t *src = (const uint8_t *)node + offsets[i];
        uint16_t plen = leaf_packed_payload_len(src);
        write_pos = (uint16_t)(write_pos - plen);
        memcpy(tmp + write_pos, src, plen);
        offsets[i] = write_pos;
    }

    if(write_pos < PAGE_SIZE){
        memcpy((uint8_t *)node + write_pos, tmp + write_pos, PAGE_SIZE - write_pos);
    }
    *leaf_node_data_start(node) = write_pos;
    *leaf_node_dead_bytes(node) = 0;
}

bool leaf_node_find(Table *table, uint32_t page_num, uint32_t key, Cursor *cursor) {
    void *node = pager_fetch_page(table->pager, page_num);
    if (node == NULL) {
        LOG_ERR("Fetch leaf page failed in leaf_node_find");
        return false;
    }
    cursor->table = table;
    cursor->page_num = page_num;
    cursor->node = node; // Giữ pin trang lá

    uint32_t num_cells = *leaf_node_num_cells(node);
    const uint32_t *keys = leaf_node_keys(node);
    cursor->cell_num = lower_bound_branchless(keys, num_cells, key);
    return true;
}

void leaf_node_insert(Cursor *cursor, uint32_t key, Row *row) {
    void *node = cursor->node;
    if (node == NULL) {
        node = pager_fetch_page(cursor->table->pager, cursor->page_num);
        if (node == NULL) {
            LOG_ERR("Fetch leaf page failed in leaf_node_insert");
            return;
        }
        cursor->node = node;
    }
    
    uint16_t val_size = packed_leaf_value_size(row);
    uint32_t needed = LEAF_NODE_SLOT_OVERHEAD + (uint32_t)val_size;

    if(leaf_node_contiguous_free(node) < needed){
        if (leaf_node_contiguous_free(node) + (uint32_t)(*leaf_node_dead_bytes(node)) >= needed) {
            leaf_node_compact(node);
        } else {
            leaf_node_split_and_insert(cursor, key, row);
            return;
        }
    }

    uint32_t num_cells = *leaf_node_num_cells(node);
    uint32_t idx = cursor->cell_num;
    if (idx > num_cells) idx = num_cells;

    /* 1. Ghi gói dữ liệu nén vào vùng đuôi trang (mọc từ phải sang trái) */
    uint16_t new_data_start = (uint16_t)(*leaf_node_data_start(node) - val_size);
    serialize_leaf_value(row, (uint8_t *)node + new_data_start);
    *leaf_node_data_start(node) = new_data_start;

    /* 2. Trượt mảng offsets[] và keys[] ở đầu trang (từ phải sang trái để không đè dữ liệu) */
    uint32_t *keys = leaf_node_keys(node);
    uint16_t *old_offsets = leaf_node_offsets(node);
    uint16_t *new_offsets = (uint16_t *)((uint8_t *)old_offsets + LEAF_NODE_KEY_SIZE);

    if (idx < num_cells) {
        memmove(new_offsets + idx + 1, old_offsets + idx, (num_cells - idx) * LEAF_NODE_OFFSET_SIZE);
    }
    if (idx > 0) {
        memmove(new_offsets, old_offsets, idx * LEAF_NODE_OFFSET_SIZE);
    }
    if (idx < num_cells) {
        memmove(keys + idx + 1, keys + idx, (num_cells - idx) * LEAF_NODE_KEY_SIZE);
    }

    keys[idx] = key;
    new_offsets[idx] = new_data_start;
    *leaf_node_num_cells(node) = num_cells + 1;

    pager_unpin_page(cursor->table->pager, cursor->page_num, true);
    cursor->node = NULL;    
}

void initialize_internal_node(void *node) {
    set_node_type(node, NODE_INTERNAL);
    set_node_root(node, 0);
    *internal_node_num_cells(node) = 0;
    *internal_node_child(node, 0) = INVALID_PAGE_NUM;
}

void create_new_root(Table *table, uint32_t right_child_page_num) {
    void *root = pager_fetch_page(table->pager, table->root_page_num);
    if (root == NULL) {
        LOG_ERR("Fetch root page failed in create_new_root");
        return;
    }
    void *right_child = pager_fetch_page(table->pager, right_child_page_num);
    if (right_child == NULL) {
        LOG_ERR("Fetch right_child page failed in create_new_root");
        pager_unpin_page(table->pager, table->root_page_num, false);
        return;
    }
    uint32_t left_child_page_num;
    void *left_child = pager_new_page(table->pager, &left_child_page_num);
    if (left_child == NULL) {
        LOG_ERR("Allocate left_child page failed in create_new_root");
        pager_unpin_page(table->pager, table->root_page_num, false);
        pager_unpin_page(table->pager, right_child_page_num, false);
        return;
    }

    memcpy(left_child, root, PAGE_SIZE);
    set_node_root(left_child, false);

    if (get_node_type(left_child) == NODE_INTERNAL) {
        uint32_t left_num_keys = *internal_node_num_cells(left_child);
        for (uint32_t i = 0; i <= left_num_keys; i++) {
            uint32_t child_page_num = *internal_node_child(left_child, i);
            void *child = pager_fetch_page(table->pager, child_page_num);
            if (child == NULL) {
                LOG_ERR("Fetch child page failed in create_new_root");
                continue;
            }
            *node_parent(child) = left_child_page_num;
            pager_unpin_page(table->pager, child_page_num, true);
        }
    }

    initialize_internal_node(root);
    set_node_root(root, 1);
    *internal_node_num_cells(root) = 1;
    *internal_node_child(root, 0) = left_child_page_num;
    uint32_t left_child_max_key = get_node_max_key(table, left_child);
    *internal_node_key(root, 0) = left_child_max_key;
    *internal_node_child(root, 1) = right_child_page_num;
    *node_parent(left_child) = table->root_page_num;
    *node_parent(right_child) = table->root_page_num;

    pager_unpin_page(table->pager, table->root_page_num, true);
    pager_unpin_page(table->pager, right_child_page_num, true);
    pager_unpin_page(table->pager, left_child_page_num, true);
}

void internal_node_key_update(void *node, uint32_t old_key, uint32_t new_key) {
    uint32_t num_keys = *internal_node_num_cells(node);
    uint32_t *keys = internal_node_keys(node);
    uint32_t idx = lower_bound_branchless(keys, num_keys, old_key);
    if (idx < num_keys && keys[idx] == old_key) {
        keys[idx] = new_key;
    }
}

uint32_t internal_node_find_child(void *node, uint32_t key) {
    uint32_t num_keys = *internal_node_num_cells(node);
    const uint32_t *keys = internal_node_keys(node);
    return lower_bound_branchless(keys, num_keys, key);
}

void internal_node_insert(Table *table, uint32_t parent_page_num, uint32_t child_page_num) {
    void *parent = pager_fetch_page(table->pager, parent_page_num);
    if (parent == NULL) {
        LOG_ERR("Fetch parent page failed in internal_node_insert");
        return;
    }
    void *child = pager_fetch_page(table->pager, child_page_num);
    if (child == NULL) {
        LOG_ERR("Fetch child page failed in internal_node_insert");
        pager_unpin_page(table->pager, parent_page_num, false);
        return;
    }
    uint32_t child_max_key = get_node_max_key(table, child);
    uint32_t index = internal_node_find_child(parent, child_max_key);
    uint32_t original_num_keys = *internal_node_num_cells(parent);

    if (original_num_keys >= INTERNAL_NODE_MAX_CELLS) {
        pager_unpin_page(table->pager, parent_page_num, false);
        pager_unpin_page(table->pager, child_page_num, false);
        internal_node_split_and_insert(table, parent_page_num, child_page_num);
        return;
    }

    uint32_t right_child_page_num = *internal_node_child(parent, original_num_keys);
    if (right_child_page_num == INVALID_PAGE_NUM) {
        *internal_node_child(parent, 0) = child_page_num;
        *node_parent(child) = parent_page_num;
        pager_unpin_page(table->pager, parent_page_num, true);
        pager_unpin_page(table->pager, child_page_num, true);
        return;
    }
    void *right_child = pager_fetch_page(table->pager, right_child_page_num);
    if (right_child == NULL) {
        LOG_ERR("Fetch right_child page failed in internal_node_insert");
        pager_unpin_page(table->pager, parent_page_num, false);
        pager_unpin_page(table->pager, child_page_num, false);
        return;
    }
    uint32_t old_right_max = get_node_max_key(table, right_child);
    pager_unpin_page(table->pager, right_child_page_num, false);

    if (old_right_max < child_max_key) {
        *internal_node_num_cells(parent) = original_num_keys + 1;
        *internal_node_child(parent, original_num_keys) = right_child_page_num;
        *internal_node_key(parent, original_num_keys) = old_right_max;
        *internal_node_child(parent, original_num_keys + 1) = child_page_num;
        *node_parent(child) = parent_page_num;
        pager_unpin_page(table->pager, parent_page_num, true);
        pager_unpin_page(table->pager, child_page_num, true);
        return;
    }

    *internal_node_num_cells(parent) = original_num_keys + 1;
    if (original_num_keys > index) {
        memmove(
            internal_node_key(parent, index + 1),
            internal_node_key(parent, index),
            (original_num_keys - index) * INTERNAL_NODE_KEY_SIZE
        );
    }
    memmove(
        internal_node_child(parent, index + 1),
        internal_node_child(parent, index),
        (original_num_keys - index + 1) * INTERNAL_NODE_CHILD_SIZE
    );
    *internal_node_child(parent, index) = child_page_num;
    *internal_node_key(parent, index) = child_max_key;
    *node_parent(child) = parent_page_num;
    pager_unpin_page(table->pager, parent_page_num, true);
    pager_unpin_page(table->pager, child_page_num, true);
}

void leaf_node_split_and_insert(Cursor *cursor, uint32_t key, Row *row) {
    void *old_node = cursor->node;
    if (old_node == NULL) {
        old_node = pager_fetch_page(cursor->table->pager, cursor->page_num);
        if (old_node == NULL) {
            LOG_ERR("Fetch old_node failed in leaf_node_split_and_insert");
            return;
        }
    }
    cursor->node = NULL;

    uint32_t old_max = get_node_max_key(cursor->table, old_node);
    uint32_t num_cells = *leaf_node_num_cells(old_node);
    uint32_t total = num_cells + 1;

    uint32_t pos = cursor->cell_num;
    if (pos > num_cells) pos = num_cells;

    /* Kiểm tra điều kiện chèn nối vào cuối trang lá ngoài cùng bên phải */
    bool is_rightmost_append = (*leaf_node_next_leaf(old_node) == 0) && (pos == num_cells);

    uint32_t new_page_num;
    void *new_node = pager_new_page(cursor->table->pager, &new_page_num);
    if (new_node == NULL) {
        LOG_ERR("Allocate new_node failed in leaf_node_split_and_insert");
        pager_unpin_page(cursor->table->pager, cursor->page_num, false);
        return;
    }

    initialize_leaf_node(new_node);
    *node_parent(new_node) = *node_parent(old_node);
    *leaf_node_next_leaf(new_node) = *leaf_node_next_leaf(old_node);
    *leaf_node_next_leaf(old_node) = new_page_num;

    uint16_t new_val_size = packed_leaf_value_size(row);
    uint32_t left_count = 0;

    if (is_rightmost_append) {
        left_count = num_cells;

        uint16_t new_start = (uint16_t)(PAGE_SIZE - new_val_size);
        serialize_leaf_value(row, (uint8_t *)new_node + new_start);
        *leaf_node_num_cells(new_node) = 1;
        *leaf_node_data_start(new_node) = new_start;
        *leaf_node_dead_bytes(new_node) = 0;
        *leaf_node_key(new_node, 0) = key;
        leaf_node_offsets(new_node)[0] = new_start;
    } else {
        uint8_t old_copy[PAGE_SIZE];
        memcpy(old_copy, old_node, PAGE_SIZE);

        const uint32_t *old_keys = leaf_node_keys(old_copy);
        const uint16_t *old_offsets = leaf_node_offsets(old_copy);

        uint32_t all_keys[LEAF_NODE_MAX_CELLS + 1];
        int32_t  src_idx[LEAF_NODE_MAX_CELLS + 1];
        uint16_t plen[LEAF_NODE_MAX_CELLS + 1];
        uint32_t total_bytes = 0;

        for (uint32_t i = 0; i < total; i++) {
            if (i < pos) {
                all_keys[i] = old_keys[i];
                src_idx[i]  = (int32_t)i;
                plen[i]     = leaf_packed_payload_len(old_copy + old_offsets[i]);
            } else if (i == pos) {
                all_keys[i] = key;
                src_idx[i]  = -1;
                plen[i]     = new_val_size;
            } else {
                all_keys[i] = old_keys[i - 1];
                src_idx[i]  = (int32_t)(i - 1);
                plen[i]     = leaf_packed_payload_len(old_copy + old_offsets[i - 1]);
            }
            total_bytes += LEAF_NODE_SLOT_OVERHEAD + (uint32_t)plen[i];
        }

        /* Chia điểm cắt theo ~50% dung lượng byte thực tế để cả 2 trang luôn vừa khít 16KB */
        uint32_t acc_bytes = 0;
        uint32_t half_bytes = total_bytes / 2;
        left_count = 1;
        for (uint32_t i = 0; i < total - 1; i++) {
            acc_bytes += LEAF_NODE_SLOT_OVERHEAD + (uint32_t)plen[i];
            left_count = i + 1;
            if (acc_bytes >= half_bytes) break;
        }
        uint32_t right_count = total - left_count;

        /* Đóng gói lại trang trái (old_node) */
        *leaf_node_num_cells(old_node) = left_count;
        uint32_t *l_keys = leaf_node_keys(old_node);
        uint16_t *l_offs = leaf_node_offsets(old_node);
        uint16_t l_pos = PAGE_SIZE;
        for (uint32_t i = 0; i < left_count; i++) {
            l_pos = (uint16_t)(l_pos - plen[i]);
            if (src_idx[i] < 0) {
                serialize_leaf_value(row, (uint8_t *)old_node + l_pos);
            } else {
                memcpy((uint8_t *)old_node + l_pos, old_copy + old_offsets[src_idx[i]], plen[i]);
            }
            l_keys[i] = all_keys[i];
            l_offs[i] = l_pos;
        }
        *leaf_node_data_start(old_node) = l_pos;
        *leaf_node_dead_bytes(old_node) = 0;

        /* Đóng gói trang phải (new_node) */
        *leaf_node_num_cells(new_node) = right_count;
        uint32_t *r_keys = leaf_node_keys(new_node);
        uint16_t *r_offs = leaf_node_offsets(new_node);
        uint16_t r_pos = PAGE_SIZE;
        for (uint32_t i = 0; i < right_count; i++) {
            uint32_t g = left_count + i;
            r_pos = (uint16_t)(r_pos - plen[g]);
            if (src_idx[g] < 0) {
                serialize_leaf_value(row, (uint8_t *)new_node + r_pos);
            } else {
                memcpy((uint8_t *)new_node + r_pos, old_copy + old_offsets[src_idx[g]], plen[g]);
            }
            r_keys[i] = all_keys[g];
            r_offs[i] = r_pos;
        }
        *leaf_node_data_start(new_node) = r_pos;
        *leaf_node_dead_bytes(new_node) = 0;
    }

    if (is_node_root(old_node)) {
        pager_unpin_page(cursor->table->pager, cursor->page_num, true);
        pager_unpin_page(cursor->table->pager, new_page_num, true);
        create_new_root(cursor->table, new_page_num);
    } else {
        uint32_t parent_page_num = *node_parent(old_node);
        uint32_t new_max = *leaf_node_key(old_node, left_count - 1);
        pager_unpin_page(cursor->table->pager, cursor->page_num, true);
        pager_unpin_page(cursor->table->pager, new_page_num, true);

        if (new_max != old_max) {
            void *parent = pager_fetch_page(cursor->table->pager, parent_page_num);
            if (parent == NULL) {
                LOG_ERR("Fetch parent page failed in leaf_node_split_and_insert");
                return;
            }
            internal_node_key_update(parent, old_max, new_max);
            pager_unpin_page(cursor->table->pager, parent_page_num, true);
        }
        internal_node_insert(cursor->table, parent_page_num, new_page_num);
    }
}

bool internal_node_find(Table *table, uint32_t key, Cursor *cursor) {
    uint32_t page_num = table->root_page_num;
    void *node = table->root_node;

    if (__builtin_expect(get_node_type(node) == NODE_INTERNAL, 1)) {
        uint32_t child_index = internal_node_find_child(node, key);
        page_num = *internal_node_child(node, child_index);
        node = pager_fetch_page(table->pager, page_num);
        if (node == NULL) {
            LOG_ERR("Fetch child page failed in internal_node_find");
            return false;
        }
        while (get_node_type(node) == NODE_INTERNAL) {
            child_index = internal_node_find_child(node, key);
            uint32_t child_num = *internal_node_child(node, child_index);
            pager_unpin_page(table->pager, page_num, false);
            page_num = child_num;
            node = pager_fetch_page(table->pager, page_num);
            if (node == NULL) {
                LOG_ERR("Fetch child page failed in internal_node_find");
                return false;
            }
        }
    } else {
        // Trường hợp bảng siêu nhỏ (< 84 dòng): root đồng thời là leaf -> pin thêm 1 lượt để cân bằng unpin của caller
        node = pager_fetch_page(table->pager, page_num);
        if (node == NULL) {
            LOG_ERR("Fetch root leaf failed in internal_node_find");
            return false;
        }
    }

    // Kéo trước 6 Cache Line (348B đầu trang lá) vào L1 trong lúc gán các trường của cursor
    const uint8_t *leaf_bytes = (const uint8_t *)node;
    __builtin_prefetch(leaf_bytes, 0, 3);
    __builtin_prefetch(leaf_bytes + 64, 0, 3);
    __builtin_prefetch(leaf_bytes + 128, 0, 3);
    __builtin_prefetch(leaf_bytes + 192, 0, 3);
    __builtin_prefetch(leaf_bytes + 256, 0, 3);
    __builtin_prefetch(leaf_bytes + 320, 0, 3);

    cursor->table = table;
    cursor->page_num = page_num;
    cursor->node = node;

    uint32_t num_cells = *leaf_node_num_cells(node);
    const uint32_t *keys = leaf_node_keys(node);
    cursor->cell_num = lower_bound_branchless(keys, num_cells, key);
    return true;
}

bool table_find(Table *table, uint32_t key, Cursor *cursor) {
    return internal_node_find(table, key, cursor);
}

void internal_node_update_key_by_child(void *parent, uint32_t target_child_page, uint32_t new_key) {
    uint32_t num_cells = *internal_node_num_cells(parent);
    if (*internal_node_child(parent, num_cells) == target_child_page) return;

    uint32_t idx = internal_node_find_child(parent, new_key);
    if (idx < num_cells && *internal_node_child(parent, idx) == target_child_page) {
        *internal_node_key(parent, idx) = new_key;
        return;
    }
    for (uint32_t i = 0; i < num_cells; i++) {
        if (*internal_node_child(parent, i) == target_child_page) {
            *internal_node_key(parent, i) = new_key;
            return;
        }
    }
}

void internal_node_split_and_insert(Table *table, uint32_t parent_page_num, uint32_t child_page_num) {
    uint32_t old_page_num = parent_page_num;
    void *old_node = pager_fetch_page(table->pager, old_page_num);
    if (old_node == NULL) {
        LOG_ERR("Fetch old_node failed in internal_node_split_and_insert");
        return;
    }

    uint32_t splitting_root = is_node_root(old_node);
    uint32_t grand_parent_page_num = splitting_root ? 0 : *node_parent(old_node);

    void *new_child = pager_fetch_page(table->pager, child_page_num);
    if (new_child == NULL) {
        LOG_ERR("Fetch new_child failed in internal_node_split_and_insert");
        pager_unpin_page(table->pager, old_page_num, false);
        return;
    }
    uint32_t new_child_max = get_node_max_key(table, new_child);
    pager_unpin_page(table->pager, child_page_num, false);

    uint32_t old_num_cells = *internal_node_num_cells(old_node);
    uint32_t old_right_page = *internal_node_child(old_node, old_num_cells);

    uint32_t total = old_num_cells + 2;
    uint32_t pages[INTERNAL_NODE_MAX_CELLS + 2];
    uint32_t keys[INTERNAL_NODE_MAX_CELLS + 2];

    uint32_t existing_count = old_num_cells + 1;
    uint32_t insert_pos = existing_count;

    for (uint32_t i = 0; i < old_num_cells; i++) {
        pages[i] = *internal_node_child(old_node, i);
        keys[i] = *internal_node_key(old_node, i);
        if (insert_pos == existing_count && new_child_max < keys[i]) {
            insert_pos = i;
        }
    }

    pager_unpin_page(table->pager, old_page_num, false);

    pages[old_num_cells] = old_right_page;
    void *old_right_node = pager_fetch_page(table->pager, old_right_page);
    if (old_right_node == NULL) {
        LOG_ERR("Fetch old_right_node failed in internal_node_split_and_insert");
        return;
    }
    keys[old_num_cells] = get_node_max_key(table, old_right_node);
    pager_unpin_page(table->pager, old_right_page, false);
    if (insert_pos == existing_count && new_child_max < keys[old_num_cells]) {
        insert_pos = old_num_cells;
    }

    for (uint32_t i = existing_count; i > insert_pos; i--) {
        pages[i] = pages[i - 1];
        keys[i] = keys[i - 1];
    }
    pages[insert_pos] = child_page_num;
    keys[insert_pos] = new_child_max;

    uint32_t new_page_num;
    void *right_node = pager_new_page(table->pager, &new_page_num);
    if (right_node == NULL) {
        LOG_ERR("Allocate right_node failed in internal_node_split_and_insert");
        return;
    }
    initialize_internal_node(right_node);
    uint32_t left_page_num = old_page_num;

    if (splitting_root) {
        pager_unpin_page(table->pager, new_page_num, true);
        create_new_root(table, new_page_num);

        void *root_node = pager_fetch_page(table->pager, table->root_page_num);
        if (root_node == NULL) {
            LOG_ERR("Fetch root_node failed after create_new_root");
            return;
        }
        left_page_num = *internal_node_child(root_node, 0);
        pager_unpin_page(table->pager, table->root_page_num, false);

        right_node = pager_fetch_page(table->pager, new_page_num);
        if (right_node == NULL) {
            LOG_ERR("Re-fetch right_node failed in internal_node_split_and_insert");
            return;
        }
    }

    uint32_t mid = total / 2;

    void *left_node = pager_fetch_page(table->pager, left_page_num);
    if (left_node == NULL) {
        LOG_ERR("Fetch left_node failed in internal_node_split_and_insert");
        pager_unpin_page(table->pager, new_page_num, true);
        return;
    }
    initialize_internal_node(left_node);
    *internal_node_num_cells(left_node) = mid - 1;
    memcpy(internal_node_key(left_node, 0), keys, (mid - 1) * INTERNAL_NODE_KEY_SIZE);
    memcpy(internal_node_child(left_node, 0), pages, mid * INTERNAL_NODE_CHILD_SIZE);
    for (uint32_t i = 0; i < mid; i++) {
        void *c = pager_fetch_page(table->pager, pages[i]);
        if (c == NULL) {
            LOG_ERR("Fetch left child failed in internal_node_split_and_insert");
            continue;
        }
        *node_parent(c) = left_page_num;
        pager_unpin_page(table->pager, pages[i], true);
    }

    uint32_t right_count = total - mid;
    *internal_node_num_cells(right_node) = right_count - 1;
    memcpy(internal_node_key(right_node, 0), &keys[mid], (right_count - 1) * INTERNAL_NODE_KEY_SIZE);
    memcpy(internal_node_child(right_node, 0), &pages[mid], right_count * INTERNAL_NODE_CHILD_SIZE);
    for (uint32_t i = 0; i < right_count; i++) {
        void *c = pager_fetch_page(table->pager, pages[mid + i]);
        if (c == NULL) {
            LOG_ERR("Fetch right child failed in internal_node_split_and_insert");
            continue;
        }
        *node_parent(c) = new_page_num;
        pager_unpin_page(table->pager, pages[mid + i], true);
    }

    uint32_t left_max = get_node_max_key(table, left_node);

    if (splitting_root) {
        *node_parent(left_node) = table->root_page_num;
        *node_parent(right_node) = table->root_page_num;
        pager_unpin_page(table->pager, left_page_num, true);
        pager_unpin_page(table->pager, new_page_num, true);

        void *root_node = pager_fetch_page(table->pager, table->root_page_num);
        if (root_node == NULL) {
            LOG_ERR("Fetch root_node failed at step 4 in internal_node_split_and_insert");
            return;
        }
        *internal_node_num_cells(root_node) = 1;
        *internal_node_child(root_node, 0) = left_page_num;
        *internal_node_key(root_node, 0) = left_max;
        *internal_node_child(root_node, 1) = new_page_num;
        pager_unpin_page(table->pager, table->root_page_num, true);
    } else {
        *node_parent(left_node) = grand_parent_page_num;
        *node_parent(right_node) = grand_parent_page_num;
        pager_unpin_page(table->pager, left_page_num, true);
        pager_unpin_page(table->pager, new_page_num, true);

        void *grand_parent = pager_fetch_page(table->pager, grand_parent_page_num);
        if (grand_parent == NULL) {
            LOG_ERR("Fetch grand_parent failed in internal_node_split_and_insert");
            return;
        }
        internal_node_update_key_by_child(grand_parent, left_page_num, left_max);
        pager_unpin_page(table->pager, grand_parent_page_num, true);

        internal_node_insert(table, grand_parent_page_num, new_page_num);
    }
}

bool table_start(Table *table, Cursor *cursor) {
    uint32_t page_num = table->root_page_num;
    void *node = table->root_node;

    if (__builtin_expect(get_node_type(node) == NODE_INTERNAL, 1)) {
        page_num = *internal_node_child(node, 0);
        node = pager_fetch_page(table->pager, page_num);
        if (node == NULL) {
            LOG_ERR("Fetch child page failed in table_start");
            return false;
        }
        while (get_node_type(node) == NODE_INTERNAL) {
            uint32_t child_page_num = *internal_node_child(node, 0);
            pager_unpin_page(table->pager, page_num, false);
            page_num = child_page_num;
            node = pager_fetch_page(table->pager, page_num);
            if (node == NULL) {
                LOG_ERR("Fetch child page failed in table_start");
                return false;
            }
        }
    } else {
        node = pager_fetch_page(table->pager, page_num);
        if (node == NULL) {
            LOG_ERR("Fetch root leaf failed in table_start");
            return false;
        }
    }

    cursor->table = table;
    cursor->page_num = page_num;
    cursor->node = node;
    cursor->cell_num = 0;
    return true;
}

void indent(uint32_t level) {
    for (uint32_t i = 0; i < level; i++) {
        printf("  ");
    }
}

void print_tree(Pager *pager, uint32_t page_num, uint32_t indentation_level) {
    void *node = pager_fetch_page(pager, page_num);
    if (node == NULL) {
        LOG_ERR("Fetch page failed in print_tree");
        return;
    }
    uint32_t num_keys, child;

    switch (get_node_type(node)) {
        case NODE_LEAF:
            num_keys = *leaf_node_num_cells(node);
            indent(indentation_level);
            printf("- leaf (size %u)\n", num_keys);
            for (uint32_t i = 0; i < num_keys; i++) {
                indent(indentation_level + 1);
                printf("- %u\n", *leaf_node_key(node, i));
            }
            break;

        case NODE_INTERNAL:
            num_keys = *internal_node_num_cells(node);
            indent(indentation_level);
            printf("- internal (size %u)\n", num_keys);
            if (num_keys > 0) {
                for (uint32_t i = 0; i < num_keys; i++) {
                    child = *internal_node_child(node, i);
                    print_tree(pager, child, indentation_level + 1);

                    indent(indentation_level + 1);
                    printf("- key %u\n", *internal_node_key(node, i));
                }
                child = *internal_node_child(node, num_keys);
                print_tree(pager, child, indentation_level + 1);
            }
            break;
    }
    pager_unpin_page(pager, page_num, false);
}