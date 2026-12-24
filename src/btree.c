#include "btree.h"
#include "table.h"

NodeTypeBTree get_node_type(void *node){
    uint8_t *bytes = (uint8_t *)node;
    return (NodeTypeBTree)bytes[NODE_TYPE_OFFSET];
}

void set_node_type(void *node, NodeTypeBTree type){
    uint8_t *bytes = (uint8_t *)node;
    bytes[NODE_TYPE_OFFSET] = (uint8_t)type;
}

bool is_node_root(void *node){
    uint8_t *bytes = (uint8_t *)node;
    return bytes[IS_ROOT_OFFSET];
}

void set_node_root(void *node, bool is_root){
    uint8_t *bytes = (uint8_t *)node;
    bytes[IS_ROOT_OFFSET] = is_root;
}

uint32_t *node_parent(void *node){
    uint8_t *bytes = (uint8_t *)node;
    return (uint32_t *)&bytes[PARENT_POINTER_OFFSET];
}

uint32_t *leaf_node_num_cells(void *node){
    uint8_t *bytes = (uint8_t *)node;
    return (uint32_t *)(bytes + LEAF_NODE_NUM_CELLS_OFFSET);
}

uint32_t *leaf_node_next_leaf(void *node){
    uint8_t *bytes = (uint8_t *)node;
    return (uint32_t *)(bytes + LEAF_NODE_NEXT_LEAF_OFFSET);
}

void *leaf_node_cell(void *node, uint32_t cell_num){
    uint8_t *bytes = (uint8_t *)node;
    return bytes + LEAF_NODE_HEADER_SIZE + cell_num * LEAF_NODE_CELL_SIZE;
}

uint32_t *leaf_node_key(void *node, uint32_t cell_num){
    uint8_t *cell = (uint8_t *)leaf_node_cell(node, cell_num);
    return (uint32_t *)(cell + LEAF_NODE_KEY_OFFSET);
}

void *leaf_node_value(void *node, uint32_t cell_num){
    uint8_t *cell = (uint8_t *)leaf_node_cell(node, cell_num);
    return cell + LEAF_NODE_VALUE_OFFSET;
}

uint32_t get_node_max_key(Table *table, void *node){
    if(node == NULL){
        LOG_ERR("get_node_max_key received NULL node");
        return 0;
    }
    switch(get_node_type(node)){
        case NODE_INTERNAL: {
            uint32_t right_child_page = *internal_node_right_child(node);
            void *right_child = pager_fetch_page(table->pager, right_child_page);
            if(right_child == NULL){
                LOG_ERR("Fetch right_child page failed in get_node_max_key");
                return 0;
            }
            uint32_t max_key = get_node_max_key(table, right_child);
            pager_unpin_page(table->pager, right_child_page, false);
            return max_key;
        }
        case NODE_LEAF: {
            uint32_t num_cells = *leaf_node_num_cells(node);
            if(num_cells == 0){
                LOG_ERR("Empty leaf node in get_node_max_key");
                return 0;
            }
            return *leaf_node_key(node, num_cells - 1);
        }
    }
    return 0;
}

void initialize_leaf_node(void *node){
    set_node_type(node, NODE_LEAF);
    set_node_root(node, 0);
    *leaf_node_num_cells(node) = 0;
    *leaf_node_next_leaf(node) = 0;
}

Cursor *leaf_node_find(Table *table, uint32_t page_num, uint32_t key){
    void *node = pager_fetch_page(table->pager, page_num);
    if(node == NULL){
        LOG_ERR("Fetch leaf page failed in leaf_node_find");
        return NULL;
    }
    Cursor *cursor = malloc(sizeof(Cursor));
    if(cursor == NULL){
        LOG_ERR("Malloc cursor failed in leaf_node_find");
        pager_unpin_page(table->pager, page_num, false);
        return NULL;
    }
    cursor->table = table;
    cursor->page_num = page_num;

    uint32_t num_cells = *leaf_node_num_cells(node);
    uint32_t min_index = 0;
    uint32_t max_index = num_cells;
    while(min_index < max_index){
        uint32_t index = min_index + ((max_index - min_index) >> 1);
        uint32_t key_at_index = *leaf_node_key(node, index);
        if(key == key_at_index){
            cursor->cell_num = index;
            pager_unpin_page(table->pager, page_num, false);
            return cursor;
        }
        if(key < key_at_index) max_index = index;
        else min_index = index + 1;
    }
    pager_unpin_page(table->pager, page_num, false);
    cursor->cell_num = min_index;
    return cursor;
}

void leaf_node_insert(Cursor *cursor, uint32_t key, Row *row){
    void *node = pager_fetch_page(cursor->table->pager, cursor->page_num);
    if(node == NULL){
        LOG_ERR("Fetch leaf page failed in leaf_node_insert");
        return;
    }
    uint32_t num_cells = *leaf_node_num_cells(node);
    if(num_cells >= LEAF_NODE_MAX_CELLS){
        pager_unpin_page(cursor->table->pager, cursor->page_num, false);
        leaf_node_split_and_insert(cursor, key, row);
        return;
    }
    if(cursor->cell_num < num_cells){
        memmove(
            leaf_node_cell(node, cursor->cell_num + 1),
            leaf_node_cell(node, cursor->cell_num),
            (num_cells - cursor->cell_num) * LEAF_NODE_CELL_SIZE
        );
    }  
    *leaf_node_num_cells(node) += 1;
    *leaf_node_key(node, cursor->cell_num) = key;
    serialize_row(row, leaf_node_value(node, cursor->cell_num));
    pager_unpin_page(cursor->table->pager, cursor->page_num, true);
}

uint32_t *internal_node_num_cells(void *node){
    uint8_t *bytes = (uint8_t *)node;
    return (uint32_t *)(bytes + INTERNAL_NODE_NUM_KEYS_OFFSET);
}

uint32_t *internal_node_right_child(void *node){
    uint8_t *bytes = (uint8_t *)node;
    return (uint32_t *)(bytes + INTERNAL_NODE_RIGHT_CHILD_OFFSET);
}

uint32_t *internal_node_cell(void *node, uint32_t cell_num){
    uint8_t *bytes = (uint8_t *)node;
    uint32_t num_keys = *internal_node_num_cells(node);
    if(cell_num >= num_keys){
        LOG_ERR("Tried to access cell_num >= num_keys in internal_node_cell");
        exit(EXIT_FAILURE);
    }
    return (uint32_t *)(bytes + INTERNAL_NODE_HEADER_SIZE + cell_num * INTERNAL_NODE_CELL_SIZE);
}

uint32_t *internal_node_child(void *node, uint32_t child_num){
    uint32_t num_keys = *internal_node_num_cells(node);
    if(child_num == num_keys) return internal_node_right_child(node);
    else if(child_num < num_keys){
        return internal_node_cell(node, child_num);
    }
    else{
        LOG_ERR("Tried to access child_num > num_keys in internal_node_child");
        exit(EXIT_FAILURE);
    }
}

uint32_t *internal_node_key(void *node, uint32_t cell_num){
    uint8_t *bytes = (uint8_t *)internal_node_cell(node, cell_num);
    return (uint32_t *)(bytes + INTERNAL_NODE_CHILD_SIZE);
}

void initialize_internal_node(void *node){
    set_node_type(node, NODE_INTERNAL);
    set_node_root(node, 0);
    *internal_node_num_cells(node) = 0;
    *internal_node_right_child(node) = INVALID_PAGE_NUM;
}

void create_new_root(Table *table, uint32_t right_child_page_num){
    void *root = pager_fetch_page(table->pager, table->root_page_num);
    if(root == NULL){
        LOG_ERR("Fetch root page failed in create_new_root");
        return;
    }
    void *right_child = pager_fetch_page(table->pager, right_child_page_num);
    if(right_child == NULL){
        LOG_ERR("Fetch right_child page failed in create_new_root");
        pager_unpin_page(table->pager, table->root_page_num, false);
        return;
    }
    uint32_t left_child_page_num;
    void *left_child = pager_new_page(table->pager, &left_child_page_num);
    if(left_child == NULL){
        LOG_ERR("Allocate left_child page failed in create_new_root");
        pager_unpin_page(table->pager, table->root_page_num, false);
        pager_unpin_page(table->pager, right_child_page_num, false);
        return;
    }

    memcpy(left_child, root, PAGE_SIZE);
    set_node_root(left_child, false);

    if(get_node_type(left_child) == NODE_INTERNAL){
        void *child;
        for(uint32_t i = 0; i < *internal_node_num_cells(left_child); i++){
            uint32_t child_page_num = *internal_node_child(left_child, i);
            child = pager_fetch_page(table->pager, child_page_num);
            if(child == NULL){
                LOG_ERR("Fetch child page failed in create_new_root");
                continue;
            }
            *node_parent(child) = left_child_page_num;
            pager_unpin_page(table->pager, child_page_num, true);
        }
        uint32_t rc_page = *internal_node_right_child(left_child);
        child = pager_fetch_page(table->pager, rc_page);
        if(child == NULL){
            LOG_ERR("Fetch left_child right_child failed in create_new_root");
        } else {
            *node_parent(child) = left_child_page_num;
            pager_unpin_page(table->pager, rc_page, true);
        }
    }

    initialize_internal_node(root);
    set_node_root(root, 1);
    *internal_node_num_cells(root) = 1;
    *internal_node_child(root, 0) = left_child_page_num;
    uint32_t left_child_max_key = get_node_max_key(table, left_child);
    *internal_node_key(root, 0) = left_child_max_key;
    *internal_node_right_child(root) = right_child_page_num;
    *node_parent(left_child) = table->root_page_num;
    *node_parent(right_child) = table->root_page_num;

    pager_unpin_page(table->pager, table->root_page_num, true);
    pager_unpin_page(table->pager, right_child_page_num, true);
    pager_unpin_page(table->pager, left_child_page_num, true);
}

void internal_node_key_update(void *node, uint32_t old_key, uint32_t new_key){
    uint32_t num_keys = *internal_node_num_cells(node);
    uint32_t left = 0;
    uint32_t right = num_keys;
    while(left < right){
        uint32_t mid = left + (right - left) / 2;
        uint32_t mid_key = *internal_node_key(node, mid);
        if(mid_key < old_key) left = mid + 1;
        else right = mid;
    }
    if(left < num_keys && *internal_node_key(node, left) == old_key){
        *internal_node_key(node, left) = new_key;
    }
}

uint32_t internal_node_find_child(void *node, uint32_t key){
    uint32_t num_keys = *internal_node_num_cells(node);
    uint32_t min_index = 0;
    uint32_t max_index = num_keys;
    while (min_index != max_index) {
        uint32_t index = min_index + (max_index - min_index) / 2;
        uint32_t key_to_right = *internal_node_key(node, index);
        if(key_to_right >= key) max_index = index;
        else min_index = index + 1;
    }
    return min_index;
}

void internal_node_insert(Table *table, uint32_t parent_page_num, uint32_t child_page_num){
    void *parent = pager_fetch_page(table->pager, parent_page_num);
    if(parent == NULL){
        LOG_ERR("Fetch parent page failed in internal_node_insert");
        return;
    }
    void *child = pager_fetch_page(table->pager, child_page_num);
    if(child == NULL){
        LOG_ERR("Fetch child page failed in internal_node_insert");
        pager_unpin_page(table->pager, parent_page_num, false);
        return;
    }
    uint32_t child_max_key = get_node_max_key(table, child);
    uint32_t index = internal_node_find_child(parent, child_max_key);
    uint32_t original_num_keys = *internal_node_num_cells(parent);
    
    if(original_num_keys >= INTERNAL_NODE_MAX_CELLS){
        pager_unpin_page(table->pager, parent_page_num, false);
        pager_unpin_page(table->pager, child_page_num, false);
        internal_node_split_and_insert(table, parent_page_num, child_page_num);
        return;
    }

    uint32_t right_child_page_num = *internal_node_right_child(parent);
    if (right_child_page_num == INVALID_PAGE_NUM) {
        *internal_node_right_child(parent) = child_page_num;
        *node_parent(child) = parent_page_num;
        pager_unpin_page(table->pager, parent_page_num, true);
        pager_unpin_page(table->pager, child_page_num, true);
        return;
    }
    void *right_child = pager_fetch_page(table->pager, right_child_page_num);
    if(right_child == NULL){
        LOG_ERR("Fetch right_child page failed in internal_node_insert");
        pager_unpin_page(table->pager, parent_page_num, false);
        pager_unpin_page(table->pager, child_page_num, false);
        return;
    }
    uint32_t old_right_max = get_node_max_key(table, right_child);
    pager_unpin_page(table->pager, right_child_page_num, false);

    if(old_right_max < child_max_key){
        *internal_node_num_cells(parent) = original_num_keys + 1;
        *internal_node_child(parent, original_num_keys) = right_child_page_num;
        *internal_node_key(parent, original_num_keys) = old_right_max;
        *internal_node_right_child(parent) = child_page_num;
        *node_parent(child) = parent_page_num;
        pager_unpin_page(table->pager, parent_page_num, true);
        pager_unpin_page(table->pager, child_page_num, true);
        return;
    }

    *internal_node_num_cells(parent) = original_num_keys + 1;
    for(uint32_t i = original_num_keys; i > index; i--){
        void *destination = internal_node_cell(parent, i);
        void *source = internal_node_cell(parent, i - 1);
        memcpy(destination, source, INTERNAL_NODE_CELL_SIZE);
    }
    *internal_node_child(parent, index) = child_page_num;
    *internal_node_key(parent, index) = child_max_key;
    *node_parent(child) = parent_page_num;
    pager_unpin_page(table->pager, parent_page_num, true);
    pager_unpin_page(table->pager, child_page_num, true);
}

void leaf_node_split_and_insert(Cursor *cursor, uint32_t key, Row *row){
    void *old_node = pager_fetch_page(cursor->table->pager, cursor->page_num);
    if(old_node == NULL){
        LOG_ERR("Fetch old_node failed in leaf_node_split_and_insert");
        return;
    }
    uint32_t old_max = get_node_max_key(cursor->table, old_node);
    uint32_t num_cells = *leaf_node_num_cells(old_node);
    uint32_t total = num_cells + 1;
    uint32_t *keys = malloc(total * sizeof(uint32_t));
    Row *rows = malloc(total * sizeof(Row));
    if(keys == NULL || rows == NULL){
        LOG_ERR("Malloc temp arrays failed in leaf_node_split_and_insert");
        free(keys);
        free(rows);
        pager_unpin_page(cursor->table->pager, cursor->page_num, false);
        return;
    }

    uint32_t pos = cursor->cell_num;
    if (pos > num_cells) pos = num_cells;

    for (uint32_t i = 0; i < pos; i++) {
        keys[i] = *leaf_node_key(old_node, i);
        deserialize_row(leaf_node_value(old_node, i), &rows[i]);
    }
    keys[pos] = key;
    rows[pos] = *row;
    for (uint32_t i = pos; i < num_cells; i++) {
        keys[i + 1] = *leaf_node_key(old_node, i);
        deserialize_row(leaf_node_value(old_node, i), &rows[i + 1]);
    }

    uint32_t new_page_num;
    void *new_node = pager_new_page(cursor->table->pager, &new_page_num);
    if(new_node == NULL){
        LOG_ERR("Allocate new_node failed in leaf_node_split_and_insert");
        free(keys);
        free(rows);
        pager_unpin_page(cursor->table->pager, cursor->page_num, false);
        return;
    }
    initialize_leaf_node(new_node);
    *node_parent(new_node) = *node_parent(old_node);
    *leaf_node_next_leaf(new_node) = *leaf_node_next_leaf(old_node);
    *leaf_node_next_leaf(old_node) = new_page_num;

    uint32_t left_count = total / 2 + (total % 2);
    uint32_t right_count = total - left_count;

    *leaf_node_num_cells(old_node) = 0;
    for (uint32_t i = 0; i < left_count; i++) {
        *leaf_node_key(old_node, i) = keys[i];
        serialize_row(&rows[i], leaf_node_value(old_node, i));
    }
    *leaf_node_num_cells(old_node) = left_count;

    for (uint32_t i = 0; i < right_count; i++) {
        *leaf_node_key(new_node, i) = keys[left_count + i];
        serialize_row(&rows[left_count + i], leaf_node_value(new_node, i));
    }
    *leaf_node_num_cells(new_node) = right_count;

    free(keys);
    free(rows);

    if (is_node_root(old_node)) {
        pager_unpin_page(cursor->table->pager, cursor->page_num, true);
        pager_unpin_page(cursor->table->pager, new_page_num, true);
        create_new_root(cursor->table, new_page_num);
    } else {
        uint32_t parent_page_num = *node_parent(old_node);
        uint32_t new_max = get_node_max_key(cursor->table, old_node);
        pager_unpin_page(cursor->table->pager, cursor->page_num, true);
        pager_unpin_page(cursor->table->pager, new_page_num, true);

        void *parent = pager_fetch_page(cursor->table->pager, parent_page_num);
        if(parent == NULL){
            LOG_ERR("Fetch parent page failed in leaf_node_split_and_insert");
            return;
        }
        internal_node_key_update(parent, old_max, new_max);
        pager_unpin_page(cursor->table->pager, parent_page_num, true);
        internal_node_insert(cursor->table, parent_page_num, new_page_num);
    }
}

Cursor *internal_node_find(Table *table, uint32_t page_num, uint32_t key){
    void *node = pager_fetch_page(table->pager, page_num);
    if(node == NULL){
        LOG_ERR("Fetch internal page failed in internal_node_find");
        return NULL;
    }
    uint32_t child_index = internal_node_find_child(node, key);
    uint32_t child_num = *internal_node_child(node, child_index);
    pager_unpin_page(table->pager, page_num, false);

    void *child = pager_fetch_page(table->pager, child_num);
    if(child == NULL){
        LOG_ERR("Fetch child page failed in internal_node_find");
        return NULL;
    }
    NodeTypeBTree child_type = get_node_type(child);
    pager_unpin_page(table->pager, child_num, false);

    switch(child_type){
        case NODE_LEAF:
            return leaf_node_find(table, child_num, key);
        case NODE_INTERNAL:
            return internal_node_find(table, child_num, key);
    }
    return NULL;
}

Cursor *table_find(Table *table, uint32_t key){
    uint32_t root_page_num = table->root_page_num;
    void *root_node = pager_fetch_page(table->pager, root_page_num);
    if(root_node == NULL){
        LOG_ERR("Fetch root page failed in table_find");
        return NULL;
    }
    if(get_node_type(root_node) == NODE_LEAF){
        pager_unpin_page(table->pager, root_page_num, false);
        return leaf_node_find(table, root_page_num, key);
    }
    else{
        pager_unpin_page(table->pager, root_page_num, false);
        return internal_node_find(table, root_page_num, key);
    }
}

void internal_node_update_key_by_child(void *parent, uint32_t target_child_page, uint32_t new_key) {
    uint32_t num_cells = *internal_node_num_cells(parent);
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
    if(old_node == NULL){
        LOG_ERR("Fetch old_node failed in internal_node_split_and_insert");
        return;
    }

    uint32_t splitting_root = is_node_root(old_node);
    uint32_t grand_parent_page_num = splitting_root ? 0 : *node_parent(old_node);

    void *new_child = pager_fetch_page(table->pager, child_page_num);
    if(new_child == NULL){
        LOG_ERR("Fetch new_child failed in internal_node_split_and_insert");
        pager_unpin_page(table->pager, old_page_num, false);
        return;
    }
    uint32_t new_child_max = get_node_max_key(table, new_child);
    pager_unpin_page(table->pager, child_page_num, false);

    uint32_t old_num_cells = *internal_node_num_cells(old_node);
    uint32_t old_right_page = *internal_node_right_child(old_node);

    // 1. Gom dãy đã sắp xếp gồm: [old_cells (0..old_num_cells-1), old_right_page] + new_child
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

    // Đã trích xuất hết dữ liệu từ old_node -> unpin old_node ngay
    pager_unpin_page(table->pager, old_page_num, false);

    pages[old_num_cells] = old_right_page;
    void *old_right_node = pager_fetch_page(table->pager, old_right_page);
    if(old_right_node == NULL){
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

    // 2. Cấp phát node phải (new_page_num) và xác định node trái (left_page_num)
    uint32_t new_page_num;
    void *right_node = pager_new_page(table->pager, &new_page_num);
    if(right_node == NULL){
        LOG_ERR("Allocate right_node failed in internal_node_split_and_insert");
        return;
    }
    initialize_internal_node(right_node);
    uint32_t left_page_num = old_page_num;

    if (splitting_root) {
        // Unpin right_node trước khi create_new_root tự fetch lại nó
        pager_unpin_page(table->pager, new_page_num, true);
        create_new_root(table, new_page_num);

        void *root_node = pager_fetch_page(table->pager, table->root_page_num);
        if(root_node == NULL){
            LOG_ERR("Fetch root_node failed after create_new_root");
            return;
        }
        left_page_num = *internal_node_child(root_node, 0);
        pager_unpin_page(table->pager, table->root_page_num, false);

        right_node = pager_fetch_page(table->pager, new_page_num);
        if(right_node == NULL){
            LOG_ERR("Re-fetch right_node failed in internal_node_split_and_insert");
            return;
        }
    }

    // 3. Chia đôi dãy [0 .. total - 1]
    uint32_t mid = total / 2;

    void *left_node = pager_fetch_page(table->pager, left_page_num);
    if(left_node == NULL){
        LOG_ERR("Fetch left_node failed in internal_node_split_and_insert");
        pager_unpin_page(table->pager, new_page_num, true);
        return;
    }
    initialize_internal_node(left_node);
    *internal_node_num_cells(left_node) = mid - 1;
    for (uint32_t i = 0; i < mid - 1; i++) {
        *internal_node_child(left_node, i) = pages[i];
        *internal_node_key(left_node, i) = keys[i];
        void *c = pager_fetch_page(table->pager, pages[i]);
        if(c == NULL){
            LOG_ERR("Fetch left child failed in internal_node_split_and_insert");
            continue;
        }
        *node_parent(c) = left_page_num;
        pager_unpin_page(table->pager, pages[i], true);
    }
    *internal_node_right_child(left_node) = pages[mid - 1];
    void *left_last_c = pager_fetch_page(table->pager, pages[mid - 1]);
    if(left_last_c == NULL){
        LOG_ERR("Fetch left_last_c failed in internal_node_split_and_insert");
    } else {
        *node_parent(left_last_c) = left_page_num;
        pager_unpin_page(table->pager, pages[mid - 1], true);
    }

    uint32_t right_count = total - mid;
    *internal_node_num_cells(right_node) = right_count - 1;
    for (uint32_t i = 0; i < right_count - 1; i++) {
        *internal_node_child(right_node, i) = pages[mid + i];
        *internal_node_key(right_node, i) = keys[mid + i];
        void *c = pager_fetch_page(table->pager, pages[mid + i]);
        if(c == NULL){
            LOG_ERR("Fetch right child failed in internal_node_split_and_insert");
            continue;
        }
        *node_parent(c) = new_page_num;
        pager_unpin_page(table->pager, pages[mid + i], true);
    }
    *internal_node_right_child(right_node) = pages[total - 1];
    void *right_last_c = pager_fetch_page(table->pager, pages[total - 1]);
    if(right_last_c == NULL){
        LOG_ERR("Fetch right_last_c failed in internal_node_split_and_insert");
    } else {
        *node_parent(right_last_c) = new_page_num;
        pager_unpin_page(table->pager, pages[total - 1], true);
    }

    // 4. Cập nhật tầng cha phía trên
    uint32_t left_max = get_node_max_key(table, left_node);

    if (splitting_root) {
        *node_parent(left_node) = table->root_page_num;
        *node_parent(right_node) = table->root_page_num;
        pager_unpin_page(table->pager, left_page_num, true);
        pager_unpin_page(table->pager, new_page_num, true);

        void *root_node = pager_fetch_page(table->pager, table->root_page_num);
        if(root_node == NULL){
            LOG_ERR("Fetch root_node failed at step 4 in internal_node_split_and_insert");
            return;
        }
        *internal_node_num_cells(root_node) = 1;
        *internal_node_child(root_node, 0) = left_page_num;
        *internal_node_key(root_node, 0) = left_max;
        *internal_node_right_child(root_node) = new_page_num;
        pager_unpin_page(table->pager, table->root_page_num, true);
    } else {
        *node_parent(left_node) = grand_parent_page_num;
        *node_parent(right_node) = grand_parent_page_num;
        pager_unpin_page(table->pager, left_page_num, true);
        pager_unpin_page(table->pager, new_page_num, true);

        void *grand_parent = pager_fetch_page(table->pager, grand_parent_page_num);
        if(grand_parent == NULL){
            LOG_ERR("Fetch grand_parent failed in internal_node_split_and_insert");
            return;
        }
        internal_node_update_key_by_child(grand_parent, left_page_num, left_max);
        pager_unpin_page(table->pager, grand_parent_page_num, true);

        internal_node_insert(table, grand_parent_page_num, new_page_num);
    }
}

Cursor *table_start(Table *table) {
    void *node = pager_fetch_page(table->pager, table->root_page_num);
    if(node == NULL){
        LOG_ERR("Fetch root page failed in table_start");
        return NULL;
    }
    Cursor *cursor = malloc(sizeof(Cursor));
    if(cursor == NULL){
        LOG_ERR("Malloc cursor failed in table_start");
        pager_unpin_page(table->pager, table->root_page_num, false);
        return NULL;
    }
    cursor->table = table;
    cursor->page_num = table->root_page_num;

    while (get_node_type(node) == NODE_INTERNAL) {
        uint32_t child_page_num = *internal_node_child(node, 0);
        pager_unpin_page(table->pager, cursor->page_num, false);
        cursor->page_num = child_page_num;
        node = pager_fetch_page(table->pager, child_page_num);
        if(node == NULL){
            free(cursor);
            LOG_ERR("Fetch child page failed in table_start");
            return NULL;
        }
    }
    if(get_node_type(node) == NODE_LEAF){
        pager_unpin_page(table->pager, cursor->page_num, false);
    }
    cursor->cell_num = 0;
    return cursor;
}

void indent(uint32_t level) {
    for (uint32_t i = 0; i < level; i++) {
        printf("  ");
    }
}

void print_tree(Pager *pager, uint32_t page_num, uint32_t indentation_level) {
    void *node = pager_fetch_page(pager, page_num);
    if(node == NULL){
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
                child = *internal_node_right_child(node);
                print_tree(pager, child, indentation_level + 1);
            }
            break;
    }
    pager_unpin_page(pager, page_num, false);
}