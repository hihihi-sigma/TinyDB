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

bool table_has_id(Table *tiny_db, size_t id){
    if(tiny_db == NULL) return false;
    for(size_t i = 0;i<tiny_db->num_rows;i++){
        if(tiny_db->rows[i].id == id) return true;
    }
    return false;
}

ExecuteResult table_insert(Table *tiny_db, const Row input){
    if(tiny_db == NULL) return EXECUTE_NULL;
    if(table_is_full(tiny_db)) return EXECUTE_TABLE_FULL;
    if(table_has_id(tiny_db, input.id)) return EXECUTE_DUPLICATE_ID;
    tiny_db->rows[tiny_db->num_rows].id = input.id;
    strcpy(tiny_db->rows[tiny_db->num_rows].username, input.username);
    strcpy(tiny_db->rows[tiny_db->num_rows].email, input.email);
    (tiny_db->num_rows)++;
    return EXECUTE_SUCCESS;
}

ExecuteResult table_select_at(Table *tiny_db, const WhereClause *where){
    if(tiny_db == NULL) return EXECUTE_NULL;
    bool found = false;
    if(where->column == WHERE_NONE){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            found = true;
            printid(tiny_db, i);
        }
    }
    else if(where->column == WHERE_ID){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            if(tiny_db->rows[i].id == where->id){
                found = true;
                printid(tiny_db, i);
            }
        }
    }
    else if(where->column == WHERE_USERNAME){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            if(strcmp(tiny_db->rows[i].username, where->str) == 0){
                found = true;
                printid(tiny_db, i);
            }
        }
    }
    else if(where->column == WHERE_EMAIL){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            if(strcmp(tiny_db->rows[i].email, where->str) == 0){
                found = true;
                printid(tiny_db, i);
            }
        }
    }
    if(!found) return EXECUTE_NOT_FOUND;
    return EXECUTE_SUCCESS;
}

ExecuteResult table_update_at(Table *tiny_db, const Row *input, const WhereClause *where){
    if(tiny_db == NULL) return EXECUTE_NULL;
    bool found = false;
    if(where->column == WHERE_ID){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            if(tiny_db->rows[i].id == where->id){
                found = true;
                strcpy(tiny_db->rows[i].username, input->username);
                strcpy(tiny_db->rows[i].email, input->email);
            }
        }
    }
    else if(where->column == WHERE_USERNAME){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            if(strcmp(tiny_db->rows[i].username, where->str) == 0){
                found = true;
                strcpy(tiny_db->rows[i].username, input->username);
                strcpy(tiny_db->rows[i].email, input->email);
            }
        }
    }
    else if(where->column == WHERE_EMAIL){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            if(strcmp(tiny_db->rows[i].email, where->str) == 0){
                found = true;
                strcpy(tiny_db->rows[i].username, input->username);
                strcpy(tiny_db->rows[i].email, input->email);
            }
        }
    }
    if(!found) return EXECUTE_NOT_FOUND;
    return EXECUTE_SUCCESS;
}

ExecuteResult table_delete_at(Table *tiny_db, const WhereClause *where){
    if(tiny_db == NULL || where == NULL) return EXECUTE_NULL;
    bool found = false;
    if(where->column == WHERE_ID){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            if(tiny_db->rows[i].id == where->id) found = true;
            if(found && i != tiny_db->num_rows - 1) tiny_db->rows[i] = tiny_db->rows[i+1];
        }
    }
    else if(where->column == WHERE_EMAIL){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            if(strcmp(tiny_db->rows[i].email, where->str) == 0) found = true;
            if(found && i != tiny_db->num_rows - 1) tiny_db->rows[i] = tiny_db->rows[i+1];
        }
    }
    else if(where->column == WHERE_USERNAME){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            if(strcmp(tiny_db->rows[i].username, where->str) == 0) found = true;
            if(found && i != tiny_db->num_rows - 1) tiny_db->rows[i] = tiny_db->rows[i+1];
        }
    }
    if(found){
        (tiny_db->num_rows)--;
        memset(&tiny_db->rows[tiny_db->num_rows], 0, sizeof(Row));
    }
    else return EXECUTE_NOT_FOUND;
    return EXECUTE_SUCCESS;
}