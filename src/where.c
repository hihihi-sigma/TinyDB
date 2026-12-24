#include <where.h>
#include <stdio.h>

bool com_int(uint32_t a, CompareOp op, uint32_t b){
    switch(op){
        case OP_EQ:  return a == b;
        case OP_NEQ: return a != b;
        case OP_LT:  return a < b;
        case OP_LTE: return a <= b;
        case OP_GT:  return a > b;
        case OP_GTE: return a >= b;
    }
    return false;
}

bool com_str(const char *a, CompareOp op, const char *b){
    int cmp = strcmp(a, b);
    switch(op){
        case OP_EQ:  return cmp == 0;
        case OP_NEQ: return cmp != 0;
        case OP_LT:  return cmp < 0;
        case OP_LTE: return cmp <= 0;
        case OP_GT:  return cmp > 0;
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
            return com_int(row->id, where->op, where->id);
        case WHERE_EMAIL:
            return com_str(row->email, where->op, where->str);
        case WHERE_USERNAME:
            return com_str(row->username, where->op, where->str);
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
    if(tl->count >= MAX_TOKENS){
        LOG_ERR("Token limit exceeded in push_token");
        return false;
    }
    char *tok = malloc(len + 1);
    if(tok == NULL){
        LOG_ERR("Malloc token failed in push_token");
        return false;
    }
    memcpy(tok, st, len);
    tok[len] = '\0';
    tl->items[tl->count] = tok;
    tl->count++;
    return true;
}

void free_token(TokenList *tl){
    if(tl == NULL) return;
    for(int i = 0; i < tl->count; i++){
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
                return false;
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
            return false;
        }
    }
    return true;
}

char *peek(const Parser *p){
    if(!p || p->error || !p->tokens || p->pos >= p->tokens->count) return NULL;
    return p->tokens->items[p->pos];
}

char *advance(Parser *p){
    if(p == NULL) return NULL;
    char *tok = peek(p);
    if(tok != NULL) (p->pos)++;
    return tok;
}

bool match(Parser *p, const char *kw){
    if(p == NULL || kw == NULL) return false;
    const char *tok = peek(p);
    if(tok == NULL) return false;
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
        LOG_ERR("Calloc WhereClause leaf failed in parse_condition");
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
        leaf->id = (uint32_t)value;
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
        free_where(left);
        p->error = true;
        return NULL;
    }
    while(match(p, "OR")){
        WhereClause *right = parse_and(p);
        if(!right || p->error){
            free_where(left);
            free_where(right);
            p->error = true;
            return NULL;
        }
        WhereClause *node = calloc(1, sizeof(WhereClause));
        if(!node){
            LOG_ERR("Calloc WhereClause failed in parse_or");
            free_where(left);
            free_where(right);
            p->error = true;
            return NULL;
        }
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
            free_where(inner);
            return NULL;
        }
        const char *close = advance(p);
        if(!close || strcmp(close, ")") != 0){
            LOG_ERR("Missing closing parenthesis ')' in parse_primary");
            free_where(inner);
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
        free_where(left);
        p->error = true;
        return NULL;
    }
    while(match(p, "AND")){
        WhereClause *right = parse_primary(p);
        if(!right || p->error){
            p->error = true;
            free_where(left);
            free_where(right);
            return NULL;
        }
        WhereClause *node = calloc(1, sizeof(WhereClause));
        if(!node){
            LOG_ERR("Calloc WhereClause failed in parse_and");
            free_where(left);
            free_where(right);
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
    if(!tokenize_where(sql, &tl)){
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