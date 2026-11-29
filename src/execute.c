#include "execute.h"

ExecuteResult execute_statement(Statement input, Table *tiny_db){
    if(tiny_db == NULL) return EXECUTE_TABLE_FULL;
    if(input.type == STATEMENT_INSERT){
        if(tiny_db->num_rows >= TABLE_MAX_ROWS){
            return EXECUTE_TABLE_FULL;
        }
        tiny_db->rows[tiny_db->num_rows].id = input.row_to_insert.id;
        strcpy(tiny_db->rows[tiny_db->num_rows].username, input.row_to_insert.username);
        strcpy(tiny_db->rows[tiny_db->num_rows].email, input.row_to_insert.email);
        (tiny_db->num_rows)++;
    }
    else if(input.type == STATEMENT_SELECT){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            printf("%u %s %s\n", tiny_db->rows[i].id, tiny_db->rows[i].username, tiny_db->rows[i].email);
        }
        if(tiny_db->num_rows == 0) printf("Table is empty\n");
    }
    else if(input.type == STATEMENT_DELETE){
        bool found = false;
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            if(tiny_db->rows[i].id == input.row_to_insert.id) found = true;
            if(found && i != tiny_db->num_rows - 1) tiny_db->rows[i] = tiny_db->rows[i+1];
        }
        if(found == false) return EXECUTE_NOT_FOUND;
        (tiny_db->num_rows)--;
        memset(&tiny_db->rows[tiny_db->num_rows], 0, sizeof(Row));
    }
    else if(input.type == STATEMENT_UPDATE){
        bool found = false;
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            if(tiny_db->rows[i].id == input.row_to_insert.id){
                found = true;
                strcpy(tiny_db->rows[i].email, input.row_to_insert.email);
                strcpy(tiny_db->rows[i].username, input.row_to_insert.username);
                break;
            }
        }
        if(found == false) return EXECUTE_NOT_FOUND;
    }
    return EXECUTE_SUCCESS;
}