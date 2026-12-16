#ifndef CURSOR
#define CURSOR
#include<stdint.h>
typedef struct Table Table;
typedef struct Cursor{
    Table *table;
    uint32_t page_num;
    uint32_t cell_num;
    bool end_of_table;
}Cursor;

#endif