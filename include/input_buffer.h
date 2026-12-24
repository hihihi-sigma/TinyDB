#ifndef INPUT_BUFFER
#define INPUT_BUFFER
#include<stdint.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#define LOG_ERR(msg) fprintf(stderr, "[ERR] %s:%d (%s): %s\n", __FILE__, __LINE__, __func__, msg)

typedef struct{
    char *Buffer;
    size_t Buffer_length;
    ssize_t input_length;
} InputBuffer;

InputBuffer *new_input_buffer(void);

void close_input_buffer(InputBuffer *input);

ssize_t my_getline(char **str, size_t *len, FILE *stream);

#endif