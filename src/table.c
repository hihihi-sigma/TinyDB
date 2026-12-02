#include "table.h"

void table_init(Table *tiny_db){
    if(tiny_db == NULL) return;
    memset(tiny_db, 0, sizeof(Table));
}

bool table_is_full(Table *tiny_db){
    if(tiny_db == NULL) return true;
    if(tiny_db->num_rows >= TABLE_MAX_ROWS) return true;
    return false;
}

void Print_Row(const Row *row){
    printf("%u %s %s\n", row->id, row->username, row->email);
}

bool table_has_id(Table *tiny_db, size_t id){
    if(tiny_db == NULL) return false;
    Row row;
    for(size_t i = 0;i<tiny_db->num_rows;i++){
        deserialize_row(row_slot(tiny_db, i), &row);
        if(row.id == id) return true;
    }
    return false;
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
    table->num_rows = pager->file_length / ROW_SIZE;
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
    uint32_t num_full_pages = table->num_rows / ROWS_PER_PAGE;
    Pager *pager = table->pager;
    for(uint32_t i = 0;i<num_full_pages;i++){
        if(pager->pages[i] == NULL) continue;
        pager_flush(pager, i, PAGE_SIZE);
        free(pager->pages[i]);
        pager->pages[i] = NULL;
    }
    uint32_t num_remaining_rows = table->num_rows % ROWS_PER_PAGE;
    if(num_remaining_rows){
        if(pager->pages[num_full_pages] != NULL){
            pager_flush(pager, num_full_pages, num_remaining_rows * ROW_SIZE);
            free(pager->pages[num_full_pages]);
            pager->pages[num_full_pages] = NULL;
        }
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

ExecuteResult table_insert(Table *tiny_db, const Row *input){
    if(tiny_db == NULL) return EXECUTE_NULL;
    if(table_is_full(tiny_db)) return EXECUTE_TABLE_FULL;
    if(table_has_id(tiny_db, input->id)) return EXECUTE_DUPLICATE_ID;
    void *slot = row_slot(tiny_db, tiny_db->num_rows);
    serialize_row(input, slot);
    (tiny_db->num_rows)++;
    return EXECUTE_SUCCESS;
}

ExecuteResult table_select_at(Table *tiny_db, const WhereClause *where){
    if(tiny_db == NULL) return EXECUTE_NULL;
    bool found = false;
    Row row;
    if(where->column == WHERE_NONE){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            found = true;
            deserialize_row(row_slot(tiny_db, i), &row);
            Print_Row(&row);
        }
    }
    else if(where->column == WHERE_ID){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            deserialize_row(row_slot(tiny_db, i), &row);
            if(row.id == where->id){
                found = true;
                Print_Row(&row);
            }
        }
    }
    else if(where->column == WHERE_USERNAME){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            deserialize_row(row_slot(tiny_db, i), &row);
            if(strcmp(row.username, where->str) == 0){
                found = true;
                Print_Row(&row);
            }
        }
    }
    else if(where->column == WHERE_EMAIL){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            deserialize_row(row_slot(tiny_db, i), &row);
            if(strcmp(row.email, where->str) == 0){
                found = true;
                Print_Row(&row);
            }
        }
    }
    if(!found) return EXECUTE_NOT_FOUND;
    return EXECUTE_SUCCESS;
}

ExecuteResult table_update_at(Table *tiny_db, Row *input, const WhereClause *where){
    if(tiny_db == NULL) return EXECUTE_NULL;
    bool found = false;
    Row row;
    if(where->column == WHERE_ID){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            deserialize_row(row_slot(tiny_db, i), &row);
            if(row.id == where->id){
                found = true;
                void *slot = row_slot(tiny_db, i);
                input->id = row.id;
                serialize_row(input, slot);
            }
        }
    }
    else if(where->column == WHERE_USERNAME){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            deserialize_row(row_slot(tiny_db, i), &row);
            if(strcmp(row.username, where->str) == 0){
                found = true;
                void *slot = row_slot(tiny_db, i);
                input->id = row.id;
                serialize_row(input, slot);
            }
        }
    }
    else if(where->column == WHERE_EMAIL){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            deserialize_row(row_slot(tiny_db, i), &row);
            if(strcmp(row.email, where->str) == 0){
                found = true;
                void *slot = row_slot(tiny_db, i);
                input->id = row.id;
                serialize_row(input, slot);
            }
        }
    }
    if(!found) return EXECUTE_NOT_FOUND;
    return EXECUTE_SUCCESS;
}

ExecuteResult table_delete_at(Table *tiny_db, const WhereClause *where){
    if(tiny_db == NULL || where == NULL) return EXECUTE_NULL;
    bool found = false;
    Row row;
    if(where->column == WHERE_ID){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            deserialize_row(row_slot(tiny_db, i), &row);
            if(row.id == where->id){
                found = true;
                for(size_t j = i;j<tiny_db->num_rows-1;j++){
                    memcpy(row_slot(tiny_db, j), row_slot(tiny_db, j+1), ROW_SIZE);
                }
                break;
            }
        }
    }
    else if(where->column == WHERE_EMAIL){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            deserialize_row(row_slot(tiny_db, i), &row);
            if(strcmp(row.email, where->str) == 0){
                found = true;
                for(size_t j = i;j<tiny_db->num_rows-1;j++){
                    memcpy(row_slot(tiny_db, j), row_slot(tiny_db, j+1), ROW_SIZE);
                }
                break;
            }
        }
    }
    else if(where->column == WHERE_USERNAME){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            deserialize_row(row_slot(tiny_db, i), &row);
            if(strcmp(row.username, where->str) == 0){
                found = true;
                for(size_t j = i;j<tiny_db->num_rows-1;j++){
                    memcpy(row_slot(tiny_db, j), row_slot(tiny_db, j+1), ROW_SIZE);
                }
                break;
            }
        }
    }
    if(found){
        (tiny_db->num_rows)--;
        memset(row_slot(tiny_db, tiny_db->num_rows), 0, ROW_SIZE);
    }
    else return EXECUTE_NOT_FOUND;
    return EXECUTE_SUCCESS;
}