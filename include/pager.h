#ifndef PAGER
#define PAGER
#include<stdbool.h>
#include<stdint.h>
#include<stdlib.h>
#include<unistd.h>
#define PAGE_SIZE 4096
#define TABLE_MAX_PAGES 2097152

typedef struct{
    int file_descriptor;
    uint32_t file_length;
    uint32_t num_pages;
    void *pages[TABLE_MAX_PAGES]; //maximum 100 pages, a page have maxumum 4kB
}Pager;

Pager *pager_open(const char *filename); // open a pager

void *pager_get_pages(Pager *pager, uint32_t page_num); // return address of the pager->pages[page_num]

void pager_flush(Pager *pager, uint32_t page_num, uint32_t size);

void pager_close(Pager *pager);

uint32_t get_unused_page_num(Pager *pager);

#endif