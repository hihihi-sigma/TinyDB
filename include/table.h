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
#define ID_SIZE 4
#define USERNAME_SIZE 64
#define EMAIL_SIZE 128
#define ID_OFFSET 0
#define USERNAME_OFFSET 4
#define EMAIL_OFFSET 68
#define ROW_SIZE 196 // 4 + 64 + 128
#define ROWS_PER_PAGE 20 // 1 pager size is 4096, each row is 196 => about 20 rows per pge
#include "where.h"
#include "pager.h"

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
    Pager *pager;
}Table; // where to store the data of each row

void table_init(Table *tiny_db);

bool table_is_full(Table *tiny_db);

void printid(Table *tiny_db, size_t id);

bool table_has_id(Table *tiny_db, size_t id);

ExecuteResult clear(Table *tiny_db);

ExecuteResult table_insert(Table *tiny_db, const Row *input);

ExecuteResult table_update_at(Table *tiny_db, Row *input, const WhereClause *where);

ExecuteResult table_delete_at(Table *tiny_db, const WhereClause *where);

ExecuteResult table_select_at(Table *tiny_db, const WhereClause *where);

Table *db_open(const char *filename);

void *row_slot(Table *table, uint32_t row_num);

void db_close(Table *table);

void serialize_row(const Row *src, void *dest);

void deserialize_row(void *src, Row *dest);

#endif

