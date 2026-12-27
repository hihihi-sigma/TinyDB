#ifndef PAGER_H
#define PAGER_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

#define PAGE_SIZE 16384 // 16 KB
#define TABLE_MAX_PAGES 2097152
#define DEFAULT_POOL_FRAMES 65536      // 64 MB mặc định (override qua TINYDB_POOL_FRAMES)
#define DIRTY_WATERMARK_PCT 70        // Ngưỡng 70% dirty frames thì xả theo lô
#define INVALID_FRAME_ID UINT32_MAX
#define INVALID_PAGE_ID  UINT32_MAX
#define LOG_ERR(msg) fprintf(stderr, "[ERR] %s:%d (%s): %s\n", __FILE__, __LINE__, __func__, msg)

typedef struct {
    uint32_t page_id;
    uint32_t pin_count;
    bool     is_dirty;
    uint8_t  ref_bit;       // Clock (Second-Chance) eviction
    bool     in_use;
    uint8_t *data;          // Trỏ tới lát cắt 4096 bytes trong arena
} BufferFrame;

typedef struct {
    uint32_t page_id;       // INVALID_PAGE_ID nếu ô trống
    uint32_t frame_id;
} HashEntry;

typedef struct {
    int          file_descriptor;
    uint64_t     file_length;
    uint32_t     num_pages;

    /* Buffer Pool */
    uint32_t     pool_capacity;
    uint32_t     clock_hand;
    uint32_t     dirty_count;
    BufferFrame *frames;
    uint8_t     *arena;

    /* Open-addressing Hash Table (kích thước lũy thừa của 2 >= 2 * pool_capacity) */
    uint32_t     hash_mask;     // hash_size - 1 (dùng bitwise AND thay cho %)
    HashEntry   *hash_table;
} Pager;

Pager   *pager_open(const char *filename);
void    *pager_fetch_page(Pager *pager, uint32_t page_num);
void    *pager_new_page(Pager *pager, uint32_t *out_page_num);
bool     pager_unpin_page(Pager *pager, uint32_t page_num, bool is_dirty);
void     pager_flush_page(Pager *pager, uint32_t page_num);
void     pager_flush_all_dirty(Pager *pager);
void     pager_reset_pool(Pager *pager);
void     pager_close(Pager *pager);
uint32_t get_unused_page_num(Pager *pager);

#ifdef TINYDB_STATS
extern uint64_t g_stat_reads, g_stat_writes, g_stat_seeks;
extern uint64_t g_stat_page_allocs, g_stat_page_gets;
extern uint64_t g_stat_cache_hits, g_stat_evictions;
#endif

#endif