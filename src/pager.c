#include "pager.h"
#include <stdio.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <io.h>
#endif

#ifdef TINYDB_STATS
uint64_t g_stat_reads = 0, g_stat_writes = 0, g_stat_seeks = 0;
uint64_t g_stat_page_allocs = 0, g_stat_page_gets = 0;
#define STAT_INC(x) ((x)++)
#else
#define STAT_INC(x) ((void)0)
#endif

static int64_t pager_seek(int fd, int64_t offset, int origin) {
    STAT_INC(g_stat_seeks);
#ifdef _WIN32
    return _lseeki64(fd, offset, origin);
#else
    return (int64_t)lseek(fd, (off_t)offset, origin);
#endif
}

Pager *pager_open(const char *filename) {
#ifdef _WIN32
    int flags = O_RDWR | O_CREAT | _O_BINARY;
#else
    int flags = O_RDWR | O_CREAT;
#endif
    int fd = open(filename, flags, S_IRUSR | S_IWUSR);
    if (fd < 0) {
        perror("Cannot read db file");
        return NULL;
    }
    uint64_t file_length = pager_seek(fd, 0, SEEK_END);
    if (file_length < 0) {
        perror("Cannot seek end of the db file");
        close(fd);
        return NULL;
    }
    Pager *pager = calloc(1, sizeof(Pager));
    if (pager == NULL) {
        close(fd);
        return NULL;
    }
    pager->file_descriptor = fd;
    pager->file_length = (uint64_t)file_length;
    pager->num_pages = (uint64_t)(file_length / PAGE_SIZE + (file_length % PAGE_SIZE != 0));

    for (size_t i = 0; i < TABLE_MAX_PAGES; i++) {
        pager->pages[i] = NULL;
    }
    return pager;
}

void *pager_get_pages(Pager *pager, uint32_t page_num) {
    if (pager == NULL || page_num >= TABLE_MAX_PAGES) return NULL;
    STAT_INC(g_stat_page_gets);
    if (pager->pages[page_num] == NULL) {
        void *page = calloc(1, PAGE_SIZE);
        if (page == NULL) {
            perror("Cannot allocate memory for page");
            return NULL;
        }
        STAT_INC(g_stat_page_allocs);

        int64_t file_len = (uint64_t)pager->file_length;
        uint32_t num_pages = (uint32_t)(file_len / PAGE_SIZE + (file_len % PAGE_SIZE != 0));
        if (page_num < num_pages) {
            int64_t offset = (int64_t)page_num * (int64_t)PAGE_SIZE;
            if (pager_seek(pager->file_descriptor, offset, SEEK_SET) < 0) {
                perror("Error seeking in db file");
                free(page);
                return NULL;
            }

            ssize_t bytes_read = read(pager->file_descriptor, page, PAGE_SIZE);
            STAT_INC(g_stat_reads);
            if (bytes_read < 0) {
                perror("Error reading page from db file");
                free(page);
                return NULL;
            }
        }
        pager->pages[page_num] = page;
        if (page_num >= pager->num_pages) pager->num_pages = page_num + 1;
    }
    return pager->pages[page_num];
}

void pager_flush(Pager *pager, uint32_t page_num, uint32_t size) {
    if (pager == NULL || page_num >= TABLE_MAX_PAGES) return;
    if (pager->pages[page_num] == NULL) {
        fprintf(stderr, "Try to flush NULL page %u\n", page_num);
        return;
    }
    int64_t offset = (int64_t)page_num * (int64_t)PAGE_SIZE;
    if (pager_seek(pager->file_descriptor, offset, SEEK_SET) < 0) {
        perror("Error seeking before flush");
        return;
    }
    ssize_t bytes_written = write(pager->file_descriptor, pager->pages[page_num], size);
    STAT_INC(g_stat_writes);
    if (bytes_written < 0) {
        perror("Error writing page to file");
        return;
    }
    uint32_t end_pos = (uint32_t)offset + (uint32_t)bytes_written;
    if (end_pos > pager->file_length) {
        pager->file_length = end_pos;
    }
}

void pager_close(Pager *pager) {
    if (pager == NULL) return;
    for (uint32_t i = 0; i < pager->num_pages; i++) {
        if (pager->pages[i] != NULL) {
            free(pager->pages[i]);
            pager->pages[i] = NULL;
        }
    }
    if (close(pager->file_descriptor) < 0) {
        perror("Error closing db file");
    }
    free(pager);
}

uint32_t get_unused_page_num(Pager *pager) {
    return pager->num_pages++;
}