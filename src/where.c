#include<where.h>
#include<stdio.h>
bool com_int(uint32_t a, CompareOp op, uint32_t b){
    switch(op){
        case OP_EQ: return a == b;
        case OP_NEQ: return a != b;
        case OP_LT: return a < b;
        case OP_LTE: return a <= b;
        case OP_GT: return a > b;
        case OP_GTE: return a >= b;
    }
    return false;
}

bool com_str(const char *a, CompareOp op, const char *b){
    int cmp = strcmp(a,b);
    switch(op){
        case OP_EQ: return cmp == 0;
        case OP_NEQ: return cmp != 0;
        case OP_LT: return cmp == -1;
        case OP_LTE: return cmp <= 0;
        case OP_GT: return cmp == 1;
        case OP_GTE: return cmp >= 0;
    }
    return false;
}

bool eval_where(const WhereClause *where, const Row *row){
    if(where == NULL) return true;
    if(where->type == TYPE_AND){
        return eval_where(where->left, row) && eval_where(where->right, row);
    }
    if(where->type == TYPE_OR){
        return eval_where(where->left, row) || eval_where(where->right, row);
    }
    switch(where->col){
        case WHERE_ID:
            return com_int(where->id, where->op, row->id);
        case WHERE_EMAIL:
            return com_str(where->str, where->op, row->email);
        case WHERE_USERNAME:
            return com_str(where->str, where->op, row->username);
        case WHERE_NONE:
            return true;
    }
    return false;
}

void free_where(WhereClause *where){
    if(where == NULL) return;
    if(where->type == TYPE_AND || where->type == TYPE_OR){
        free_where(where->left);
        free_where(where->right);
    }
    free(where);
}

bool push_token(TokenList *tl, const char *st, size_t len){
    if(tl == NULL) return false;
    if(len == 0) return true;
    if(tl->count >= MAX_TOKENS) return false;
    char *tok = malloc(len + 1);
    if(tok == NULL) return 0;
    memcpy(tok, st, len);
    tok[len] = '\0';
    tl->items[tl->count] = tok;
    tl->count++;
    return 1;
}

void free_token(TokenList *tl){
    if(tl == NULL) return;
    for(int i = 0;i<tl->count;i++){
        free(tl->items[i]);
        tl->items[i] = NULL;
    }
    tl->count = 0;
}

bool tokenize_where(const char *src, TokenList *tl){
    if(src == NULL || tl == NULL) return false;
    tl->count = 0;
    size_t i = 0;
    while(src[i] != '\0'){
        if(isspace((unsigned char)src[i])){
            i++;
            continue;
        }
        if(src[i] == '(' || src[i] == ')'){
            if(!push_token(tl, src + i, 1)){
                free_token(tl);
                return 0;
            }
            i++;
            continue;
        }
        size_t start = i;
        while(src[i] != '\0' && !isspace((unsigned char)src[i]) && src[i] != '(' && src[i] != ')'){
            i++;
        }
        if(!push_token(tl, src + start, i - start)){
            free_token(tl);
            return 0;
        }
    }
    return 1;
}

char *peek(const Parser *p){
    if(!p || p->error || !p->tokens || p->pos >= p->tokens->count) return NULL;
    return p->tokens->items[p->pos];
}

char *advance(Parser *p){
    if(p == NULL) return false;
    char *tok = peek(p);
    if(tok != NULL) (p->pos)++;
    return tok;
}

bool match(Parser *p, const char *kw){
    if(p == NULL || kw == NULL) return false;
    const char *tok = peek(p);
    if(strcasecmp(tok, kw) == 0){
        p->pos++;
        return true;
    }
    return false;
}

WhereClause *parse_condition(Parser *p){
    const char *col = advance(p);
    const char *op = advance(p);
    const char *val = advance(p);
    if(!col || !op || !val){
        p->error = true;
        return NULL;
    }

    WhereClause *leaf = calloc(1, sizeof(*leaf));
    if(!leaf){
        p->error = true;
        return NULL;
    }
    leaf->type = TYPE_COND;
    if(strcasecmp(col, "id") == 0) leaf->col = WHERE_ID;
    else if(strcasecmp(col, "email") == 0) leaf->col = WHERE_EMAIL;
    else if(strcasecmp(col, "username") == 0) leaf->col = WHERE_USERNAME;
    else{
        free(leaf);
        p->error = true;
        return NULL;
    }

    if(strcmp(op, "=") == 0) leaf->op = OP_EQ;
    else if(strcmp(op, "!=") == 0) leaf->op = OP_NEQ;
    else if(strcmp(op, "<") == 0) leaf->op = OP_LT;
    else if(strcmp(op, "<=") == 0) leaf->op = OP_LTE;
    else if(strcmp(op, ">") == 0) leaf->op = OP_GT;
    else if(strcmp(op, ">=") == 0) leaf->op = OP_GTE;
    else{
        free(leaf);
        p->error = true;
        return NULL;
    }

    if(leaf->col == WHERE_ID){
        errno = 0;
        char *endptr = NULL;
        unsigned long value = strtoul(val, &endptr, 10);
        if(*endptr != '\0' || val[0] == '-' || *val == '\0' || errno == ERANGE || value > UINT32_MAX){
            free(leaf);
            p->error = true;
            return NULL;
        }
        leaf->id = value;
    }
    else{
        size_t len = strlen(val);
        if(len == 0 || len >= sizeof(leaf->str)){
            free(leaf);
            p->error = true;
            return NULL;
        }
        memcpy(leaf->str, val, len);
    }
    return leaf;
}

WhereClause *parse_or(Parser *p){
    WhereClause *left = parse_and(p);
    if(!left || p->error){
        free(left);
        p->error = true;
        return NULL;
    }
    while(match(p, "OR")){
        WhereClause *right = parse_and(p);
        if(!right || p->error){
            free(left);
            free(right);
            p->error = true;
            return NULL;
        }
        WhereClause *node = calloc(1, sizeof(WhereClause));
        node->left = left;
        node->right = right;
        node->type = TYPE_OR;
        left = node;
    }
    return left;
}

WhereClause *parse_primary(Parser *p){
    const char *tok = peek(p);
    if(!tok){
        p->error = true;
        return NULL;
    }
    if(strcmp(tok, "(") == 0){
        advance(p);
        WhereClause *inner = parse_or(p);
        if(!inner || p->error){
            p->error = true;
            free(inner);
            return NULL;
        }
        const char *close = advance(p);
        if(strcmp(close, ")") != 0){
            free(inner);
            p->error = true;
            return NULL;
        }
        return inner;
    }
    return parse_condition(p);
}

WhereClause *parse_and(Parser *p){
    WhereClause *left = parse_primary(p);
    if(!left || p->error){
        free(left);
        p->error = true;
        return NULL;
    }
    while(match(p, "AND")){
        WhereClause *right = parse_primary(p);
        if(!right || p->error){
            p->error = true;
            free(left);
            free(right);
            return NULL;
        }
        WhereClause *node = calloc(1, sizeof(WhereClause));
        if(!node){
            free(left);
            free(right);
            p->error = true;
            return NULL;
        }
        node->left = left;
        node->right = right;
        node->type = TYPE_AND;
        left = node;
    }
    return left;
}

WhereClause *parse_where(const char *sql){
    if(!sql) return NULL;
    TokenList tl;
    memset(&tl, 0, sizeof(TokenList));
    Parser p;
    p.error = false;
    if(tokenize_where(sql, &tl) == 0){
        free_token(&tl);
        return NULL;
    }
    p.tokens = &tl;
    p.count = tl.count;
    p.pos = 0;
    WhereClause *root = parse_or(&p);
    if(!root || p.error || p.pos < p.count){
        free_where(root);
        free_token(&tl);
        return NULL;
    }
    free_token(&tl);
    return root;
}

// gcc -Wall -Wextra -DTEST_WHERE where.c -o w.exe
// ./w.exe

// void print_ast(WhereClause *where, int depth){
//     printf("%d\n", depth);
//     if(!where) return;
//     for(int i = 0;i<depth;i++){
//         printf("   ");
//     }    
//     if(where->type == TYPE_AND){
//         printf("AND\n");
//         print_ast(where->left, depth+1);
//         print_ast(where->right, depth+1);
//     }
//     else if(where->type == TYPE_OR){
//         printf("OR\n");
//         print_ast(where->left, depth+1);
//         print_ast(where->right, depth+1);
//     }
//     else if(where->type == TYPE_COND){
//         if(where->col == WHERE_ID){
//             printf("%d %u\n", where->op, where->id);
//         }
//         else{
//             printf("%d %s\n", where->op, where->str);
//         }
//     }
// }

// int main(void) {
//     const char *sql = "(email = khanhskibidi o or id > 10) AND username = alice or id = 1 AND email != bob";
//     TokenList tl;
//     tokenize_where(sql, &tl);
//     for(int i = 0;i<tl.count;i++){
//         printf("%s\n", tl.items[i]);
//     }
//     Parser p;
//     p.tokens = &tl;
//     p.error = false;
//     p.pos = 0;
//     WhereClause *root = parse_or(&p);
//     print_ast(root, 0);
// }