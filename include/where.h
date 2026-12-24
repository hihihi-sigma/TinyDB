#ifndef WHERE
#define WHERE
#include<stdint.h>
#include<string.h>
#include<stdbool.h>
#include<ctype.h>
#include<stdlib.h>
#include "row.h"
#define MAX_TOKENS 128
#define LOG_ERR(msg) fprintf(stderr, "[ERR] %s:%d (%s): %s\n", __FILE__, __LINE__, __func__, msg)

typedef enum{
    WHERE_ID,
    WHERE_USERNAME,
    WHERE_EMAIL,
    WHERE_NONE
}WhereType;

typedef enum{
    TYPE_COND,
    TYPE_AND,
    TYPE_OR
}NodeType;

typedef enum{
    OP_EQ, // =
    OP_NEQ, // !=
    OP_LT, // <
    OP_LTE, // <=
    OP_GT, // >
    OP_GTE // >=
}CompareOp;

typedef struct WhereNode{
    NodeType type;

    // if NODE_ONE
    WhereType col;
    CompareOp op;
    uint32_t id;
    char str[128];

    // 
    struct WhereNode *left;
    struct WhereNode *right;
}WhereClause;

typedef struct{
    char *items[MAX_TOKENS];
    int count;
}TokenList;

bool com_int(uint32_t a, CompareOp op, uint32_t b);

bool com_str(const char *a, CompareOp, const char *b);

bool eval_where(const WhereClause *where, const Row *row);

void free_where(WhereClause *where);

bool push_token(TokenList *tl, const char *st, size_t len);

void free_token(TokenList *tl);

bool tokenize_where(const char *src, TokenList *tl);

typedef struct{
    const TokenList *tokens;
    int pos;
    int count;
    bool error;
}Parser;

char *peek(const Parser *p);

char *advance(Parser *p);

bool match(Parser *p, const char *kw);

WhereClause *parse_condition(Parser *p);

WhereClause *parse_primary(Parser *p);

WhereClause *parse_and(Parser *p);

WhereClause *parse_or(Parser *p);

WhereClause *parse_where(const char *sql);

#endif