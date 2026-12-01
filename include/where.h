#ifndef WHERE
#define WHERE
#include<stdint.h>
#include<string.h>

typedef enum{
    WHERE_NONE,
    WHERE_ID,
    WHERE_USERNAME,
    WHERE_EMAIL
}WhereType;

typedef struct{
    WhereType column;
    uint32_t id;
    char str[128];
}WhereClause;

#endif