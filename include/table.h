#ifndef TABLE
#define TABLE
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<stdio.h>
#define TABLE_MAX_ROWS 10000005
#define ID_SIZE 4
#define USERNAME_SIZE 64
#define EMAIL_SIZE 128
#define ID_OFFSET 0
#define USERNAME_OFFSET 4
#define EMAIL_OFFSET 68
#define ROW_SIZE 196 // 4 + 64 + 128
#define ROWS_PER_PAGE 20 // 1 pager size is 4096, each row is 196 => about 20 rows per pges
#include "pager.h"
#include "parserr.h"
#include "btree.h"
#include "row.h"
#include "cursor.h"
#define LOG_ERR(msg) fprintf(stderr, "[ERR] %s:%d (%s): %s\n", __FILE__, __LINE__, __func__, msg)

typedef enum{
    EXECUTE_SUCCESS,
    EXECUTE_TABLE_FULL,
    EXECUTE_NOT_FOUND, // if cannot find the index to delete
    EXECUTE_NULL, // if code run into DB null
    EXECUTE_DUPLICATE_ID,
    EXECUTE_TX_ALREADY_ACTIVE,
    EXECUTE_NO_ACTIVE_TX,
    EXECUTE_TX_FAILED
}ExecuteResult; // check that if the statement is executed success or not

typedef struct Table{
    uint32_t root_page_num;
    Pager *pager;
    void *root_node;
}Table; // where to store the data of each row

void table_init(Table *table);

bool table_is_full(Table *table);

void printid(Table *table, size_t id);

bool table_has_id(Table *table, size_t id);

ExecuteResult clear(Table *table);

typedef struct {
    bool has_start;
    Cursor *cursor;
    bool has_end;
    uint32_t end_val;
    bool end_inclusive;
} IdRange;

bool is_exact_id_eq(const WhereClause *sql);

bool is_id_range_cond(const WhereClause *sql);

ExecuteResult table_insert(Table *table, const Row *input);

ExecuteResult table_update_at(Table *table, Row *input, const WhereClause *sql);

ExecuteResult table_delete_at(Table *table, const WhereClause *sql);

ExecuteResult table_select_at(Table *table, const WhereClause *sql);

Table *db_open(const char *filename);

void db_close(Table *table);

ExecuteResult table_begin(Table *table);

ExecuteResult table_commit(Table *table);

ExecuteResult table_rollback(Table *table);

#endif

