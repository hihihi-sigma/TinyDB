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

    bool found = false;
    bool all = (sql->col == WHERE_NONE);
    Row row;

    Cursor *cursor = table_start(tiny_db);
    while (true) {
        void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
        uint32_t num_cells = *leaf_node_num_cells(node);

        while (cursor->cell_num < num_cells) {
            deserialize_row(leaf_node_value(node, cursor->cell_num), &row);
            if (all || eval_where(sql, &row)) {
                found = true;
                Print_Row(&row);
            }
            cursor->cell_num += 1;
        }

        uint32_t next_page_num = *leaf_node_next_leaf(node);
        if (next_page_num == 0) break;
        cursor->page_num = next_page_num;
        cursor->cell_num = 0;
    }

    free(cursor);
    if (!found) return EXECUTE_NOT_FOUND;
    return EXECUTE_SUCCESS;
}

ExecuteResult table_update_at(Table *tiny_db, Row *input, const WhereClause *sql) {
    if (tiny_db == NULL || input == NULL || sql == NULL) return EXECUTE_NULL;

    bool found = false;
    bool all = (sql->col == WHERE_NONE);
    Row row;

    Cursor *cursor = table_start(tiny_db);
    while (true) {
        void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
        uint32_t num_cells = *leaf_node_num_cells(node);

        while (cursor->cell_num < num_cells) {
            void *value_ptr = leaf_node_value(node, cursor->cell_num);
            deserialize_row(value_ptr, &row);

            if (all || eval_where(sql, &row)) {
                found = true;
                Row updated = *input;
                updated.id = row.id; // giữ nguyên key (id) để không phá vỡ thứ tự B+Tree
                serialize_row(&updated, value_ptr);
            }
            cursor->cell_num += 1;
        }

        uint32_t next_page_num = *leaf_node_next_leaf(node);
        if (next_page_num == 0) break;
        cursor->page_num = next_page_num;
        cursor->cell_num = 0;
    }

    free(cursor);
    if (!found) return EXECUTE_NOT_FOUND;
    return EXECUTE_SUCCESS;
}

ExecuteResult table_delete_at(Table *tiny_db, const WhereClause *sql) {
    if (tiny_db == NULL || sql == NULL) return EXECUTE_NULL;

    bool found = false;
    bool all = (sql->col == WHERE_NONE);
    Row row;

    Cursor *cursor = table_start(tiny_db);
    while (true) {
        void *node = pager_get_pages(tiny_db->pager, cursor->page_num);
        uint32_t num_cells = *leaf_node_num_cells(node);

        uint32_t i = 0;
        while (i < num_cells) {
            deserialize_row(leaf_node_value(node, i), &row);

            if (all || eval_where(sql, &row)) {
                found = true;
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
                // Không tăng i vì phần tử kế tiếp vừa dịch sang vị trí i
            } else {
                i += 1;
            }
        }

        uint32_t next_page_num = *leaf_node_next_leaf(node);
        if (next_page_num == 0) break;
        cursor->page_num = next_page_num;
        cursor->cell_num = 0;
    }

    free(cursor);
    if (!found) return EXECUTE_NOT_FOUND;
    return EXECUTE_SUCCESS;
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