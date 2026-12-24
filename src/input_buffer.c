#include "input_buffer.h"
#include <stdlib.h>

InputBuffer *new_input_buffer(void){
    InputBuffer *ptr = malloc(sizeof(InputBuffer));
    if(ptr == NULL){
        LOG_ERR("Malloc InputBuffer failed");
        return NULL;
    }
    ptr->Buffer = NULL;
    ptr->Buffer_length = 0;
    ptr->input_length = 0;
    return ptr;
}

void close_input_buffer(InputBuffer *input){
    if(input == NULL) return;
    free(input->Buffer);
    free(input);
}

ssize_t my_getline(char **str, size_t *len, FILE *stream){
    if(str == NULL || len == NULL || stream == NULL) return -1;
    if(*str == NULL || *len == 0){
        size_t init_cap = 128;
        char *buf = malloc(init_cap);
        if(buf == NULL){
            LOG_ERR("Malloc line buffer failed in my_getline");
            return -1;
        }
        *str = buf;
        *len = init_cap;
    }
    size_t pos = 0;
    while(1){
        if(pos + 1 >= *len){
            size_t new_cap = (*len) * 2;
            char *new_buf = realloc(*str, new_cap);
            if(new_buf == NULL){
                LOG_ERR("Realloc line buffer failed in my_getline");
                return -1;
            }
            *str = new_buf;
            *len = new_cap;
        }
        if(fgets(*str + pos, (int)(*len - pos), stream) == NULL){
            if(pos == 0) return -1;
            break;
        }
        pos += strlen(*str + pos);
        if(pos > 0 && (*str)[pos - 1] == '\n'){
            break;
        }
    }
    return (ssize_t)pos;
}