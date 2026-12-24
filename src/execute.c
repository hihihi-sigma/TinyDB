#include "execute.h"
#include "table.h"

ExecuteResult execute_statement(Table *tiny_db, Statement *input){
    if(tiny_db == NULL || input == NULL){
        LOG_ERR("execute_statement received NULL table or statement");
        return EXECUTE_NULL;
    }
    if(input->type == STATEMENT_CLEAR){
        return clear(tiny_db);
    }
    if(input->type == STATEMENT_INSERT){
        return table_insert(tiny_db, &input->row_to_insert);
    }
    else if(input->type == STATEMENT_SELECT){
        return table_select_at(tiny_db, input->where);
    }
    else if(input->type == STATEMENT_DELETE){
        return table_delete_at(tiny_db, input->where);
    }
    else if(input->type == STATEMENT_UPDATE){
        return table_update_at(tiny_db, &input->row_to_insert, input->where);
    }
    return EXECUTE_SUCCESS;
}