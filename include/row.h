#ifndef ROW
#define ROW
#define COLUMN_USERNAME_SIZE 63
#define COLUMN_EMAIL_SIZE 127
#include<stdint.h>
#define LOG_ERR(msg) fprintf(stderr, "[ERR] %s:%d (%s): %s\n", __FILE__, __LINE__, __func__, msg)
typedef struct Row{
    uint32_t id;
    char username[COLUMN_USERNAME_SIZE + 1];
    char email[COLUMN_EMAIL_SIZE + 1];
}Row; //

#endif