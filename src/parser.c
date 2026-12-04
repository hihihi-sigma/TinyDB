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
        return MetaCommandResult_SUCCESS;
    }
    return MetaCommandResult_UNRECOGNIZED_COMMAND;
}

bool is_blank_rest(char *str){
    while(*str == ' ' || *str == '\n' || *str == '\r' || *str == '\t') str++;
    return *str == '\0';
}

PrepareResult parse_where_clause(char *str, WhereClause *where){
    char col[32] = {0}; // id || username || gmail
    char op[4] = {0}; // =
    char val[128] = {0}; // maxmimum size cua usernam / gmail
    while(*str == ' ' || *str == '\t') str++;
    if(strcmp(str, "*") == 0){
        where->column = WHERE_NONE;
        return PrepareResult_SUCCESS;
    }
    if(!str_ieq(str, "WHERE ", 6, 0)) return PrepareResult_SYNTAX_ERROR;
    int n = sscanf(str + 6, "%31s %3s %127s", col, op, val);
    if(n != 3 || strcmp(op, "=")) return PrepareResult_SYNTAX_ERROR;
    if(str_ieq(col, "id", 2, 1)){
        if(val[0] == '-') return PrepareResult_SYNTAX_ERROR;
        if(sscanf(val, "%u", &where->id) != 1) return PrepareResult_SYNTAX_ERROR;
        where->column = WHERE_ID;
    }
    else if(str_ieq(col, "username", 8, 1)){
        strcpy(where->str, val);
        where->column = WHERE_USERNAME;
    }
    else if(str_ieq(col, "email", 5, 1)){
        strcpy(where->str, val);
        where->column = WHERE_EMAIL;
    }
    else return PrepareResult_SYNTAX_ERROR;
    return PrepareResult_SUCCESS;
}

PrepareResult prepare_statement(InputBuffer *input, Statement *statement){
    if(input == NULL || input->Buffer == NULL) return PrepareResult_UNRECOGNIZED_STATEMENT;
    if(str_ieq(input->Buffer, "clear", 5, 1)){
        statement->type = STATEMENT_CLEAR;
        return PrepareResult_SUCCESS;
    }
    else if(str_ieq(input->Buffer, "SELECT ", 7, 0)){
        statement->type = STATEMENT_SELECT;
        memset(&statement->where, 0, sizeof(WhereClause));
        return parse_where_clause(input->Buffer + 7, &statement->where);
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
        memset(&statement->where, 0, sizeof(WhereClause));
        return parse_where_clause(input->Buffer + 4, &statement->where);
    }
    else if(str_ieq(input->Buffer, "UPDATE ", 7, 0)){
        statement->type = STATEMENT_UPDATE;
        memset(&statement->where, 0, sizeof(WhereClause));
        int offset = 0;
        int n = sscanf(input->Buffer + 7, "%63s %127s %n", statement->row_to_insert.username, statement->row_to_insert.email, &offset);
        if(n != 2) return PrepareResult_SYNTAX_ERROR;
        return parse_where_clause(input->Buffer + 7 + offset, &statement->where);
    }
    return PrepareResult_UNRECOGNIZED_STATEMENT;
}