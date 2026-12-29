#ifndef PARSERR
#define PARSERR
#include "input_buffer.h"
#include "where.h"
#include "row.h"
#include<stdbool.h>
#include<ctype.h>
#define LOG_ERR(msg) fprintf(stderr, "[ERR] %s:%d (%s): %s\n", __FILE__, __LINE__, __func__, msg)

typedef enum{
    MetaCommandResult_SUCCESS,
    MetaCommandResult_UNRECOGNIZED_COMMAND
}MetaCommandResult; // work with some statement start with . (Ex: .exit)

typedef enum{
    PrepareResult_SUCCESS,
    PrepareResult_SYNTAX_ERROR,
    PrepareResult_UNRECOGNIZED_STATEMENT
}PrepareResult; // check that if the statement is correct or not 

typedef enum{
    STATEMENT_INSERT,
    STATEMENT_SELECT,
    STATEMENT_DELETE,
    STATEMENT_UPDATE,
    STATEMENT_CLEAR,
    STATEMENT_BEGIN,
    STATEMENT_COMMIT,
    STATEMENT_ROLLBACK
}StatementType; // check which type of statement is

typedef struct{
    StatementType type;
    Row row_to_insert; // if type = DEL => id = delete this id
    WhereClause *where;
}Statement; // which statemnt and insert

bool is_blank_rest(char *str);

bool str_ieq(const char *a, const char *b, size_t len, bool exact_match);

MetaCommandResult do_meta_command(InputBuffer *input);

PrepareResult prepare_statement(InputBuffer *input, Statement *statement);

PrepareResult parse_where_clause(char *str, WhereClause *where);

#endif