#ifndef EXECUTE
#define EXECUTE
#include "table.h"
#define LOG_ERR(msg) fprintf(stderr, "[ERR] %s:%d (%s): %s\n", __FILE__, __LINE__, __func__, msg)
ExecuteResult execute_statement(Table *tiny_db, Statement *input);

#endif