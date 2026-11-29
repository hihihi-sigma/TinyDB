#include "parserr.h"
#include "table.h"
#include "input_buffer.h"
#include<stdlib.h>

bool str_ieq(const char *a, const char *b, size_t len, bool exact_match){
    if(a == NULL || b == NULL) return false;
    for(size_t i = 0;i<len;i++){
        if(a[i] == '\0' || b[i] == '\0') return false;
        if(tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    }
    if(exact_match) return a[len] == '\0' && b[len] == '\0';
    return true;
}

MetaCommandResult do_meta_command(InputBuffer *input){
    if(input == NULL || input->Buffer == NULL) return MetaCommandResult_UNRECOGNIZED_COMMAND;
    if(str_ieq(input->Buffer, ".exit", 5, 1)){
        close_input_buffer(input);
        exit(EXIT_SUCCESS);
    }
    return MetaCommandResult_UNRECOGNIZED_COMMAND;
}

PrepareResult prepare_statement(InputBuffer *input, Statement *statement){
    if(input == NULL || input->Buffer == NULL) return PrepareResult_UNRECOGNIZED_STATEMENT;
    if(str_ieq(input->Buffer, "SELECT", 6, 1)){
        statement->type = STATEMENT_SELECT;
        return PrepareResult_SUCCESS;
    }
    else if(str_ieq(input->Buffer, "INSERT ", 7, 0)){
        statement->type = STATEMENT_INSERT;
        if(input->Buffer[7] == '-') return PrepareResult_SYNTAX_ERROR;
        int n = sscanf(input->Buffer + 7, "%u %63s %127s", &statement->row_to_insert.id,
                                                     statement->row_to_insert.username,
                                                     statement->row_to_insert.email);
        if(n != 3) return PrepareResult_SYNTAX_ERROR;   
        return PrepareResult_SUCCESS;
    }
    else if(str_ieq(input->Buffer, "DEL ", 4, 0)){
        statement->type = STATEMENT_DELETE;
        if(input->Buffer[4] == '-') return PrepareResult_SYNTAX_ERROR;
        int n = sscanf(input->Buffer + 4, "%u", &statement->row_to_insert.id);
        if(n != 1) return PrepareResult_SYNTAX_ERROR;
        return PrepareResult_SUCCESS;
    }
    else if(str_ieq(input->Buffer, "UPDATE ", 7, 0)){
        statement->type = STATEMENT_UPDATE;
        if(input->Buffer[7] == '-') return PrepareResult_SYNTAX_ERROR;
        int n = sscanf(input->Buffer + 7, "%u %63s %127s", &statement->row_to_insert.id,
                                                     statement->row_to_insert.username,
                                                     statement->row_to_insert.email);
        if(n != 3) return PrepareResult_SYNTAX_ERROR;
        return PrepareResult_SUCCESS;
    }
    return PrepareResult_UNRECOGNIZED_STATEMENT;
}
