#include "pager.h"
#include<stdio.h>
#include<fcntl.h>
#include<unistd.h>
#include<stdlib.h>
#include<sys/stat.h>

Pager *pager_open(const char *filename){
    int fd = open(filename,
                  O_RDWR | O_CREAT, // read + write / create new file if not exist
                  S_IRUSR | S_IWUSR); // permission to read file
    if(fd < 0){
        perror("Cannot read db file");
        return NULL;
    }
    off_t file_length = lseek(fd, 0, SEEK_END);
    if(file_length < 0){
        perror("Cannot seek end of the db file");
        close(fd);
        return NULL;
    }
    Pager *pager = calloc(1, sizeof(Pager));
    if(pager == NULL){
        close(fd);
        return NULL;
    }
    pager->file_descriptor = fd;
    pager->file_length = (uint32_t)file_length;
    pager->num_pages = pager->file_length / PAGE_SIZE + (pager->file_length % PAGE_SIZE != 0);

    for(size_t i = 0;i<TABLE_MAX_PAGES;i++){
        pager->pages[i] = NULL;
    }
    return pager;
}

void *pager_get_pages(Pager *pager, uint32_t page_num){
    if(pager == NULL || page_num >= TABLE_MAX_PAGES) return NULL;
    if(pager->pages[page_num] == NULL){
        void *page = calloc(1, PAGE_SIZE);
        if(page == NULL){
            perror("Cannot allocate memory for page"); // het ram
            return NULL;
        }

        uint32_t num_pages = pager->file_length / PAGE_SIZE + (pager->file_length % PAGE_SIZE != 0);
        if(page_num < num_pages){ // if the page_num we want to go into has exist
            off_t offset = (off_t)page_num * PAGE_SIZE;
            if(lseek(pager->file_descriptor, offset, SEEK_SET) < 0){
                perror("Error seeking in db file");
                free(page);
                return NULL;
            }

            ssize_t bytes_read = read(pager->file_descriptor, page, PAGE_SIZE);
            if(bytes_read < 0){
                perror("Error reading page from db file");
                free(page);
                return NULL;
            }
        }
        pager->pages[page_num] = page;
        if(page_num >= pager->num_pages) pager->num_pages = page_num + 1;
    }
    return pager->pages[page_num];
}

void pager_flush(Pager *pager, uint32_t page_num, uint32_t size){ // flush data from RAM to db file of page_num and size
    if(pager == NULL || page_num >= TABLE_MAX_PAGES) return;
    if(pager->pages[page_num] == NULL){
        printf("Try to flush NULL page\n");
        return;
    }
    off_t offset = (off_t)page_num * PAGE_SIZE;
    if(lseek(pager->file_descriptor, offset, SEEK_SET) < 0){
        perror("Error seeking before flush");
        return;
    }
    ssize_t bytes_written = write(pager->file_descriptor, pager->pages[page_num], size);
    if(bytes_written < 0){
        perror("Error writing page to file");
        return;
    }
}

void pager_close(Pager *pager){
    if(pager == NULL) return;
    for(uint32_t i = 0;i<pager->num_pages;i++){
        if(pager->pages[i] != NULL){
            free(pager->pages[i]);
            pager->pages[i] = NULL; // even though it is free, we still have to put it back to NULL
        }
    }
    if(close(pager->file_descriptor) < 0){
        perror("Error closing db file");
    }
    free(pager);
}

uint32_t get_unused_page_num(Pager *pager){
    return pager->num_pages++;
}