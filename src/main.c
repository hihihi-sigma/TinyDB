#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include "table.h"
#include "input_buffer.h"
#include "parserr.h"
#include "execute.h"

static void print(void){
    printf("Tinydb> ");
    fflush(stdout);
}

static void trim_trailing_newline(char *str, ssize_t *len){
    if(str == NULL || len == NULL || (*len) <= 0) return;
    if(*len > 0 && str[*len - 1] == '\n'){
        str[*len - 1] = '\0';
        (*len)--;
    }
}

static int is_blank_or_spaces(const char *s){
    int idx = 0;
    while(s[idx] != '\0'){
        if(s[idx] != ' ' && s[idx] != '\t') return 0;
        idx++;
    }
    return 1;
}

int main(void){
    InputBuffer *input = new_input_buffer();
    if(input == NULL) return 1;

    Table *tiny_db = db_open("test.db");
    if(tiny_db == NULL){
        LOG_ERR("Failed to open database test.db");
        close_input_buffer(input);
        return 1;
    }

    while(1){
        print();
        ssize_t len = my_getline(&input->Buffer, &input->Buffer_length, stdin);
        if(len < 0) break;
        input->input_length = len;
        trim_trailing_newline(input->Buffer, &input->input_length);
        if(is_blank_or_spaces(input->Buffer)) continue;

        if(str_ieq(input->Buffer, ".", 1, 0)){
            if(do_meta_command(input) == MetaCommandResult_SUCCESS) break;
            else{
                printf("Unrecognized command %s \n", input->Buffer);
                continue;
            }
        }

        Statement now = {0};
        PrepareResult prep = prepare_statement(input, &now);
        if(prep != PrepareResult_SUCCESS){
            if(prep == PrepareResult_SYNTAX_ERROR) printf("Syntax Error\n");
            else if(prep == PrepareResult_UNRECOGNIZED_STATEMENT) printf("Unrecognized Statement\n");
            free_where(now.where);
            continue;
        }

        ExecuteResult exe = execute_statement(tiny_db, &now);
        if(exe == EXECUTE_TABLE_FULL){
            printf("Table Full\n");
        }
        else if(exe == EXECUTE_NOT_FOUND){
            printf("Index Not Found\n");
        }
        else if(exe == EXECUTE_DUPLICATE_ID){
            printf("Duplicated ID\n");
        }
        else if(exe == EXECUTE_NULL){
            printf("NULL\n");
        }
        else if(exe == EXECUTE_TX_ALREADY_ACTIVE){
            printf("Transaction already active\n");
        }
        else if(exe == EXECUTE_NO_ACTIVE_TX){
            printf("No active transaction\n");
        }
        else if(exe == EXECUTE_TX_FAILED){
            printf("Transaction failed\n");
        }
        else{
            printf("Executed Successfully\n");
        }
        free_where(now.where);
    }

    close_input_buffer(input);
    db_close(tiny_db);
    return 0;
}