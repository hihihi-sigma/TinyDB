#include "execute.h"
#include "table.h"

ExecuteResult execute_statement(Table *tiny_db, Statement input){
    if(tiny_db == NULL) return EXECUTE_TABLE_FULL;
    if(input.type == STATEMENT_INSERT){
        return table_insert(tiny_db, input.row_to_insert);  
    }
    else if(input.type == STATEMENT_SELECT){
        for(size_t i = 0;i<tiny_db->num_rows;i++){
            printid(tiny_db, i);
        }
        if(tiny_db->num_rows == 0) printf("Table is empty\n");
    }
    else if(input.type == STATEMENT_DELETE){
        return table_delete(tiny_db, input.row_to_insert.id);
    }
    else if(input.type == STATEMENT_UPDATE){
        return table_update(tiny_db, input.row_to_insert);
    }
    return EXECUTE_SUCCESS;
}