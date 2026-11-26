#ifndef INPUT_BUFFER
#define INPUT_BUFFER
#include<stdint.h>
#include<stdio.h>

typedef struct{
    char *Buffer;
    size_t Buffer_length;
    ssize_t input_length;
} InputBuffer;

static InputBuffer *new_input_buffer(void);

static void close_input_buffer(InputBuffer *input);

ssize_t my_getline(char **str, size_t *len, FILE *stream);

#endif