#ifndef TINYDB_ROW_H
#define TINYDB_ROW_H
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<stdio.h>
#define COLUMN_USERNAME_SIZE 63
#define COLUMN_EMAIL_SIZE 127
#define TABLE_MAX_ROWS 1024
#include "where.h"

typedef enum{
    EXECUTE_SUCCESS,
    EXECUTE_TABLE_FULL,
    EXECUTE_NOT_FOUND, // if cannot find the index to delete
    EXECUTE_NULL, // if code run into DB null
    EXECUTE_DUPLICATE_ID
}ExecuteResult; // check that if the statement is executed success or not

typedef struct{
    uint32_t id;
    char username[COLUMN_USERNAME_SIZE + 1];
    char email[COLUMN_EMAIL_SIZE + 1];
}Row; //

typedef struct{
    size_t num_rows;
    Row rows[TABLE_MAX_ROWS];
}Table; // where to store the data of each row

void table_init(Table *tiny_db);

bool table_is_full(Table *tiny_db);

void printid(Table *tiny_db, size_t id);

bool table_has_id(Table *tiny_db, size_t id);

ExecuteResult table_insert(Table *tiny_db, Row input);

ExecuteResult table_update_at(Table *tiny_db, const Row *input, const WhereClause *where);

ExecuteResult table_delete_at(Table *tiny_db, const WhereClause *where);

ExecuteResult table_select_at(Table *tiny_db, const WhereClause *where);
#endif