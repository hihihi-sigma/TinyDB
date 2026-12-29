#include "parserr.h"
#include "table.h"
#include "input_buffer.h"
#include <stdlib.h>

bool str_ieq(const char *a, const char *b, size_t len, bool exact_match){
    if(a == NULL || b == NULL) return false;
    for(size_t i = 0; i < len; i++){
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
    if(!where || !str) return PrepareResult_SYNTAX_ERROR;
    while(*str == ' ' || *str == '\t') str++;
    if(strcmp(str, "*") == 0){
        where->col = WHERE_NONE;
        return PrepareResult_SUCCESS;
    }
    if(!str_ieq(str, "WHERE ", 6, 0)) return PrepareResult_SYNTAX_ERROR;
    const char *cond = str + 6;
    while(*cond == ' ' || *cond == '\t') cond++;
    WhereClause *parsed = parse_where(cond);
    if(!parsed) return PrepareResult_SYNTAX_ERROR;
    *where = *parsed;
    free(parsed);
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
        statement->where = calloc(1, sizeof(WhereClause));
        if(!statement->where){
            LOG_ERR("Calloc WhereClause failed in prepare_statement (SELECT)");
            return PrepareResult_SYNTAX_ERROR;
        }
        return parse_where_clause(input->Buffer + 7, statement->where);
    }
    else if(str_ieq(input->Buffer, "INSERT ", 7, 0)){
        statement->type = STATEMENT_INSERT;
        statement->where = NULL;
        if(input->Buffer[7] == '-') return PrepareResult_SYNTAX_ERROR;
        int chars_read = 0;
        int n = sscanf(input->Buffer + 7, "%u %63s %127s %n",
                       &statement->row_to_insert.id,
                       statement->row_to_insert.username,
                       statement->row_to_insert.email,
                       &chars_read);
        if(n != 3) return PrepareResult_SYNTAX_ERROR;
        const char *rest = input->Buffer + 7 + chars_read;
        while(*rest != '\0'){
            if(!isspace((unsigned char)*rest)) return PrepareResult_SYNTAX_ERROR;
            rest++;
        }
        return PrepareResult_SUCCESS;
    }
    else if(str_ieq(input->Buffer, "DEL ", 4, 0)){
        statement->type = STATEMENT_DELETE;
        statement->where = calloc(1, sizeof(WhereClause));
        if(!statement->where){
            LOG_ERR("Calloc WhereClause failed in prepare_statement (DEL)");
            return PrepareResult_SYNTAX_ERROR;
        }
        return parse_where_clause(input->Buffer + 4, statement->where);
    }
    else if(str_ieq(input->Buffer, "UPDATE ", 7, 0)){
        statement->type = STATEMENT_UPDATE;
        statement->where = calloc(1, sizeof(WhereClause));
        if(!statement->where){
            LOG_ERR("Calloc WhereClause failed in prepare_statement (UPDATE)");
            return PrepareResult_SYNTAX_ERROR;
        }
        int offset = 0;
        int n = sscanf(input->Buffer + 7, "%63s %127s %n",
                       statement->row_to_insert.username,
                       statement->row_to_insert.email,
                       &offset);
        if(n != 2) return PrepareResult_SYNTAX_ERROR;
        return parse_where_clause(input->Buffer + 7 + offset, statement->where);
    }
    else if(str_ieq(input->Buffer, "BEGIN", 5, 0) && is_blank_rest(input->Buffer + 5)){
        statement->type = STATEMENT_BEGIN;
        return PrepareResult_SUCCESS;
    }
    else if(str_ieq(input->Buffer, "COMMIT", 6, 0) && is_blank_rest(input->Buffer + 6)){
        statement->type = STATEMENT_COMMIT;
        return PrepareResult_SUCCESS;
    }
    else if(str_ieq(input->Buffer, "ROLLBACK", 8, 0) && is_blank_rest(input->Buffer + 8)){
        statement->type = STATEMENT_ROLLBACK;
        return PrepareResult_SUCCESS;
    }
    return PrepareResult_UNRECOGNIZED_STATEMENT;
}