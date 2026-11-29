#include "table.h"

void table_init(Table *tiny_db){
    memset(tiny_db, 0, sizeof(&tiny_db));
}

bool table_is_full(Table *tiny_db){
    if(tiny_db->num_rows >= TABLE_MAX_ROWS) return true;
    return false;
}

void printid(Table *tiny_db, size_t id){
    printf("%u %s %s\n", tiny_db->rows[id].id, tiny_db->rows[id].username, tiny_db->rows[id].email);
}

ExecuteResult table_insert(Table *tiny_db, const Row input){
    if(tiny_db == NULL) return EXECUTE_NULL;
    if(table_is_full(tiny_db)) return EXECUTE_TABLE_FULL;
    tiny_db->rows[tiny_db->num_rows].id = input.id;
    strcpy(tiny_db->rows[tiny_db->num_rows].username, input.username);
    strcpy(tiny_db->rows[tiny_db->num_rows].email, input.email);
    (tiny_db->num_rows)++;
    return EXECUTE_SUCCESS;
}

ExecuteResult table_delete(Table *tiny_db, size_t id){
    if(tiny_db == NULL) return EXECUTE_NULL;
    bool found = false;
    for(size_t i = 0;i<tiny_db->num_rows;i++){
        if(tiny_db->rows[i].id == id) found = true;
        if(found && i != tiny_db->num_rows - 1) tiny_db->rows[i] = tiny_db->rows[i+1];
    }
    if(found == false) return EXECUTE_NOT_FOUND;
    (tiny_db->num_rows)--;
    memset(&tiny_db->rows[tiny_db->num_rows], 0, sizeof(Row));
    return EXECUTE_SUCCESS;
}

ExecuteResult table_update(Table *tiny_db, Row input){
    if(tiny_db == NULL) return EXECUTE_NULL;
    bool found = false;
    for(size_t i = 0;i<tiny_db->num_rows;i++){
        if(tiny_db->rows[i].id == input.id){
            found = true;
            strcpy(tiny_db->rows[i].email, input.email);
            strcpy(tiny_db->rows[i].username, input.username);
            break;
        }
    }
    if(found == false) return EXECUTE_NOT_FOUND;
    return EXECUTE_SUCCESS;
}