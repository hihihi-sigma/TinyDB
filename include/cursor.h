#ifndef CURSOR
#define CURSOR
#include<stdint.h>
#define LOG_ERR(msg) fprintf(stderr, "[ERR] %s:%d (%s): %s\n", __FILE__, __LINE__, __func__, msg)
typedef struct Table Table;
typedef struct Cursor{
    Table *table;
    uint32_t page_num;
    uint32_t cell_num;
    bool end_of_table;
    void *node;
}Cursor;

#endif