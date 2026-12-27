#include "pager.h"
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <io.h>
#endif

#ifdef TINYDB_STATS
uint64_t g_stat_reads = 0, g_stat_writes = 0, g_stat_seeks = 0;
uint64_t g_stat_page_allocs = 0, g_stat_page_gets = 0;
uint64_t g_stat_cache_hits = 0, g_stat_evictions = 0;
#define STAT_INC(x) ((x)++)
#else
#define STAT_INC(x) ((void)0)
#endif

#define COALESCE_MAX_PAGES 16  // 256 KB staging buffer cho write coalescing
#define MAX_REF_SCORE      3   // Clock-Sweep / Second-Chance nhiều mức bảo vệ internal nodes

static inline int64_t pager_seek(int fd, int64_t offset, int origin) {
    STAT_INC(g_stat_seeks);
#ifdef _WIN32
    return _lseeki64(fd, offset, origin);
#else
    return (int64_t)lseek(fd, (off_t)offset, origin);
#endif
}

static inline uint32_t hash_page_id(uint32_t page_id, uint32_t mask) {
    uint32_t h = page_id * 2654435761u;
    h ^= (h >> 16);
    return h & mask;
}

static uint32_t next_pow2(uint32_t v) {
    if (v <= 2) return 2;
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    return v + 1;
}

/* --- Fast-path Hash Lookup (Inlined cho đường nóng fetch / unpin) --- */

static inline uint32_t hash_lookup_fast(const Pager * restrict pager, uint32_t page_id) {
    const uint32_t mask = pager->hash_mask;
    const HashEntry * restrict ht = pager->hash_table;
    uint32_t slot = hash_page_id(page_id, mask);
    for (;;) {
        uint32_t k = ht[slot].page_id;
        if (__builtin_expect(k == page_id, 1)) return ht[slot].frame_id;
        if (k == INVALID_PAGE_ID) return INVALID_FRAME_ID;
        slot = (slot + 1) & mask;
    }
}

static void hash_insert(Pager * restrict pager, uint32_t page_id, uint32_t frame_id) {
    uint32_t mask = pager->hash_mask;
    HashEntry * restrict ht = pager->hash_table;
    uint32_t slot = hash_page_id(page_id, mask);
    while (ht[slot].page_id != INVALID_PAGE_ID) {
        if (ht[slot].page_id == page_id) {
            ht[slot].frame_id = frame_id;
            return;
        }
        slot = (slot + 1) & mask;
    }
    ht[slot].page_id = page_id;
    ht[slot].frame_id = frame_id;
}

static void hash_remove(Pager * restrict pager, uint32_t page_id) {
    uint32_t mask = pager->hash_mask;
    HashEntry * restrict ht = pager->hash_table;
    uint32_t slot = hash_page_id(page_id, mask);
    while (ht[slot].page_id != INVALID_PAGE_ID) {
        if (ht[slot].page_id == page_id) {
            uint32_t curr = slot;
            uint32_t nxt = (curr + 1) & mask;
            while (ht[nxt].page_id != INVALID_PAGE_ID) {
                uint32_t home = hash_page_id(ht[nxt].page_id, mask);
                if (((nxt - home) & mask) >= ((nxt - curr) & mask)) {
                    ht[curr] = ht[nxt];
                    curr = nxt;
                }
                nxt = (nxt + 1) & mask;
            }
            ht[curr].page_id = INVALID_PAGE_ID;
            ht[curr].frame_id = INVALID_FRAME_ID;
            return;
        }
        slot = (slot + 1) & mask;
    }
}

/* --- Low-level Disk Write & Write Coalescing --- */

static void write_single_frame(Pager *pager, BufferFrame *frame) {
    int64_t offset = (int64_t)frame->page_id * (int64_t)PAGE_SIZE;
    if (pager_seek(pager->file_descriptor, offset, SEEK_SET) < 0) {
        LOG_ERR("Error seeking before flush in write_single_frame");
        return;
    }
    ssize_t written = write(pager->file_descriptor, frame->data, PAGE_SIZE);
    STAT_INC(g_stat_writes);
    if (written < 0) {
        LOG_ERR("Error writing page to file in write_single_frame");
        return;
    }
    uint64_t end_pos = (uint64_t)offset + (uint64_t)written;
    if (end_pos > pager->file_length) pager->file_length = end_pos;
    if (frame->is_dirty) {
        frame->is_dirty = false;
        if (pager->dirty_count > 0) pager->dirty_count--;
    }
}

typedef struct {
    uint32_t page_id;
    uint32_t frame_id;
} DirtyItem;

static int cmp_dirty_by_page_id(const void *a, const void *b) {
    uint32_t pa = ((const DirtyItem *)a)->page_id;
    uint32_t pb = ((const DirtyItem *)b)->page_id;
    return (pa > pb) - (pa < pb);
}

static void pager_flush_dirty_batch(Pager *pager, bool only_unpinned) {
    if (pager->dirty_count == 0) return;

    DirtyItem *list = malloc(pager->dirty_count * sizeof(DirtyItem));
    if (list == NULL) {
        for (uint32_t i = 0; i < pager->pool_capacity; i++) {
            BufferFrame *f = &pager->frames[i];
            if (f->in_use && f->is_dirty && (!only_unpinned || f->pin_count == 0)) {
                write_single_frame(pager, f);
            }
        }
        return;
    }

    uint32_t count = 0;
    for (uint32_t i = 0; i < pager->pool_capacity; i++) {
        BufferFrame *f = &pager->frames[i];
        if (f->in_use && f->is_dirty && (!only_unpinned || f->pin_count == 0)) {
            list[count].page_id = f->page_id;
            list[count].frame_id = i;
            count++;
        }
    }

    if (count == 0) {
        free(list);
        return;
    }

    qsort(list, count, sizeof(DirtyItem), cmp_dirty_by_page_id);

    uint8_t staging[COALESCE_MAX_PAGES * PAGE_SIZE];  // Stack 256KB -> bỏ malloc/free mỗi lần flush
    uint32_t idx = 0;
    while (idx < count) {
        uint32_t run = 1;
        while (idx + run < count && run < COALESCE_MAX_PAGES
               && list[idx + run].page_id == list[idx + run - 1].page_id + 1) {
            run++;
        }
        if (run == 1) {
            write_single_frame(pager, &pager->frames[list[idx].frame_id]);
        } else {
            for (uint32_t k = 0; k < run; k++) {
                BufferFrame *f = &pager->frames[list[idx + k].frame_id];
                memcpy(staging + (size_t)k * PAGE_SIZE, f->data, PAGE_SIZE);
            }
            int64_t offset = (int64_t)list[idx].page_id * (int64_t)PAGE_SIZE;
            size_t total_bytes = (size_t)run * PAGE_SIZE;
            if (pager_seek(pager->file_descriptor, offset, SEEK_SET) >= 0) {
                ssize_t written = write(pager->file_descriptor, staging, total_bytes);
                STAT_INC(g_stat_writes);
                if (written > 0) {
                    uint64_t end_pos = (uint64_t)offset + (uint64_t)total_bytes;
                    if (end_pos > pager->file_length) pager->file_length = end_pos;
                } else {
                    LOG_ERR("Coalesced write failed in pager_flush_dirty_batch");
                }
            } else {
                LOG_ERR("Seek failed in pager_flush_dirty_batch");
            }
            for (uint32_t k = 0; k < run; k++) {
                BufferFrame *f = &pager->frames[list[idx + k].frame_id];
                if (f->is_dirty) {
                    f->is_dirty = false;
                    if (pager->dirty_count > 0) pager->dirty_count--;
                }
            }
        }
        idx += run;
    }
    free(list);
}

/* --- Frame Acquisition & Multi-Chance Clock Eviction --- */

static uint32_t acquire_victim_frame(Pager *pager) {
    uint32_t cap = pager->pool_capacity;

    /* Fast-path: khi pool chưa đầy (num_pages <= cap), lấy trực tiếp theo clock_hand O(1) */
    uint32_t hand = pager->clock_hand;
    if (!pager->frames[hand].in_use) {
        pager->clock_hand = (hand + 1 == cap) ? 0 : hand + 1;
        return hand;
    }

    /* Quét tìm slot trống còn lại nếu có */
    for (uint32_t i = 1; i < cap; i++) {
        uint32_t fid = hand + i;
        if (fid >= cap) fid -= cap;
        if (!pager->frames[fid].in_use) {
            pager->clock_hand = (fid + 1 == cap) ? 0 : fid + 1;
            return fid;
        }
    }

    /* Multi-chance Clock Sweep: bảo vệ các trang hot (Root / Internal nodes) */
    uint32_t max_steps = (MAX_REF_SCORE + 2) * cap;
    for (uint32_t pass = 0; pass < max_steps; pass++) {
        uint32_t fid = pager->clock_hand;
        pager->clock_hand = (fid + 1 == cap) ? 0 : fid + 1;
        BufferFrame *f = &pager->frames[fid];

        if (f->pin_count > 0) continue;

        if (f->ref_bit > 0) {
            f->ref_bit--;
            continue;
        }

        if (f->is_dirty) {
            write_single_frame(pager, f);
        }
        hash_remove(pager, f->page_id);
        f->in_use = false;
        f->page_id = INVALID_PAGE_ID;
        STAT_INC(g_stat_evictions);
        return fid;
    }

    LOG_ERR("Buffer Pool exhausted: all frames are pinned!");
    return INVALID_FRAME_ID;
}

/* --- Public Pager API --- */

Pager *pager_open(const char *filename) {
#ifdef _WIN32
    int flags = O_RDWR | O_CREAT | _O_BINARY;
#else
    int flags = O_RDWR | O_CREAT;
#endif
    int fd = open(filename, flags, S_IRUSR | S_IWUSR);
    if (fd < 0) {
        LOG_ERR("Cannot open db file in pager_open");
        return NULL;
    }
    int64_t file_length = pager_seek(fd, 0, SEEK_END);
    if (file_length < 0) {
        LOG_ERR("Cannot seek end of db file in pager_open");
        close(fd);
        return NULL;
    }

    uint32_t cap = DEFAULT_POOL_FRAMES;
    const char *env_frames = getenv("TINYDB_POOL_FRAMES");
    if (env_frames != NULL && env_frames[0] != '\0') {
        long parsed = strtol(env_frames, NULL, 10);
        if (parsed >= 16 && parsed <= TABLE_MAX_PAGES) {
            cap = (uint32_t)parsed;
        }
    }

    Pager *pager = calloc(1, sizeof(Pager));
    if (pager == NULL) {
        LOG_ERR("Calloc Pager failed in pager_open");
        close(fd);
        return NULL;
    }

    pager->file_descriptor = fd;
    pager->file_length = (uint64_t)file_length;
    pager->num_pages = (uint32_t)(file_length / PAGE_SIZE + (file_length % PAGE_SIZE != 0));
    pager->pool_capacity = cap;

    pager->frames = calloc(cap, sizeof(BufferFrame));
    pager->arena = malloc((size_t)cap * PAGE_SIZE);
    /* Tăng hệ số bảng băm lên 4x để load factor <= 25%, giảm va chạm tuyến tính về ~1.0 probe */
    uint32_t hash_size = next_pow2(cap * 4);
    pager->hash_mask = hash_size - 1;
    pager->hash_table = malloc(hash_size * sizeof(HashEntry));

    if (!pager->frames || !pager->arena || !pager->hash_table) {
        LOG_ERR("Cannot allocate Buffer Pool memory in pager_open");
        free(pager->frames);
        free(pager->arena);
        free(pager->hash_table);
        free(pager);
        close(fd);
        return NULL;
    }

    for (uint32_t i = 0; i < cap; i++) {
        pager->frames[i].page_id = INVALID_PAGE_ID;
        pager->frames[i].data = pager->arena + (size_t)i * PAGE_SIZE;
    }
    for (uint32_t i = 0; i < hash_size; i++) {
        pager->hash_table[i].page_id = INVALID_PAGE_ID;
        pager->hash_table[i].frame_id = INVALID_FRAME_ID;
    }

    return pager;
}

void *pager_fetch_page(Pager *pager, uint32_t page_num) {
    if (__builtin_expect(pager == NULL || page_num >= TABLE_MAX_PAGES, 0)) {
        LOG_ERR("Invalid pager or page_num out of bounds in pager_fetch_page");
        return NULL;
    }
    STAT_INC(g_stat_page_gets);

    uint32_t fid = hash_lookup_fast(pager, page_num);
    if (__builtin_expect(fid != INVALID_FRAME_ID, 1)) {
        STAT_INC(g_stat_cache_hits);
        BufferFrame *f = &pager->frames[fid];
        f->pin_count++;
        if (f->ref_bit < MAX_REF_SCORE) f->ref_bit++;
        return f->data;
    }

    /* Cache Miss */
    fid = acquire_victim_frame(pager);
    if (fid == INVALID_FRAME_ID) {
        LOG_ERR("acquire_victim_frame failed in pager_fetch_page");
        return NULL;
    }

    BufferFrame *f = &pager->frames[fid];
    uint32_t disk_pages = (uint32_t)(pager->file_length / PAGE_SIZE + (pager->file_length % PAGE_SIZE != 0));
    if (page_num < disk_pages) {
        int64_t offset = (int64_t)page_num * (int64_t)PAGE_SIZE;
        if (pager_seek(pager->file_descriptor, offset, SEEK_SET) < 0) {
            LOG_ERR("Error seeking in db file in pager_fetch_page");
            return NULL;
        }
        ssize_t bytes_read = read(pager->file_descriptor, f->data, PAGE_SIZE);
        STAT_INC(g_stat_reads);
        if (bytes_read < 0) {
            LOG_ERR("Error reading page from db file in pager_fetch_page");
            return NULL;
        }
        if ((size_t)bytes_read < PAGE_SIZE) {
            memset(f->data + bytes_read, 0, PAGE_SIZE - (size_t)bytes_read);
        }
    } else {
        memset(f->data, 0, PAGE_SIZE);
    }

    f->page_id = page_num;
    f->pin_count = 1;
    f->is_dirty = false;
    f->ref_bit = 1;
    f->in_use = true;
    hash_insert(pager, page_num, fid);

    if (page_num >= pager->num_pages) {
        pager->num_pages = page_num + 1;
    }
    return f->data;
}

void *pager_new_page(Pager *pager, uint32_t *out_page_num) {
    if (__builtin_expect(pager == NULL || pager->num_pages >= TABLE_MAX_PAGES, 0)) {
        LOG_ERR("Invalid pager or TABLE_MAX_PAGES reached in pager_new_page");
        return NULL;
    }
    STAT_INC(g_stat_page_gets);
    STAT_INC(g_stat_page_allocs);

    uint32_t fid = acquire_victim_frame(pager);
    if (fid == INVALID_FRAME_ID) {
        LOG_ERR("acquire_victim_frame failed in pager_new_page");
        return NULL;
    }

    uint32_t new_id = pager->num_pages++;
    BufferFrame *f = &pager->frames[fid];
    memset(f->data, 0, PAGE_SIZE);

    f->page_id = new_id;
    f->pin_count = 1;
    f->is_dirty = true;
    f->ref_bit = 1;
    f->in_use = true;
    pager->dirty_count++;
    hash_insert(pager, new_id, fid);

    if (out_page_num != NULL) *out_page_num = new_id;
    return f->data;
}

bool pager_unpin_page(Pager *pager, uint32_t page_num, bool is_dirty) {
    if (__builtin_expect(pager == NULL, 0)) return false;

    uint32_t fid = hash_lookup_fast(pager, page_num);
    if (__builtin_expect(fid == INVALID_FRAME_ID, 0)) {
        LOG_ERR("Attempted to unpin page not in Buffer Pool");
        return false;
    }

    BufferFrame *f = &pager->frames[fid];
    if (__builtin_expect(f->pin_count == 0, 0)) {
        LOG_ERR("Unpinning page that already has pin_count == 0");
        return false;
    }

    if (is_dirty && !f->is_dirty) {
        f->is_dirty = true;
        pager->dirty_count++;
    }
    f->pin_count--;

    if (__builtin_expect(pager->dirty_count * 100 >= pager->pool_capacity * DIRTY_WATERMARK_PCT, 0)) {
        pager_flush_dirty_batch(pager, true);
    }
    return true;
}

void pager_flush_page(Pager *pager, uint32_t page_num) {
    if (pager == NULL) return;
    uint32_t fid = hash_lookup_fast(pager, page_num);
    if (fid != INVALID_FRAME_ID) {
        write_single_frame(pager, &pager->frames[fid]);
    }
}

void pager_flush_all_dirty(Pager *pager) {
    if (pager == NULL) return;
    pager_flush_dirty_batch(pager, false);
}

void pager_reset_pool(Pager *pager) {
    if (pager == NULL) return;
    for (uint32_t i = 0; i < pager->pool_capacity; i++) {
        pager->frames[i].page_id = INVALID_PAGE_ID;
        pager->frames[i].pin_count = 0;
        pager->frames[i].is_dirty = false;
        pager->frames[i].ref_bit = 0;
        pager->frames[i].in_use = false;
    }
    uint32_t hash_size = pager->hash_mask + 1;
    for (uint32_t i = 0; i < hash_size; i++) {
        pager->hash_table[i].page_id = INVALID_PAGE_ID;
        pager->hash_table[i].frame_id = INVALID_FRAME_ID;
    }
    pager->clock_hand = 0;
    pager->dirty_count = 0;
    pager->file_length = 0;
    pager->num_pages = 0;
    if (ftruncate(pager->file_descriptor, 0) < 0) {
        LOG_ERR("Error truncating db file in pager_reset_pool");
    }
    pager_seek(pager->file_descriptor, 0, SEEK_SET);
}

void pager_close(Pager *pager) {
    if (pager == NULL) return;
    for (uint32_t i = 0; i < pager->pool_capacity; i++) {
        if (pager->frames[i].in_use && pager->frames[i].pin_count > 0) {
            fprintf(stderr, "[PIN LEAK] page_id=%u still pinned (count=%u) at pager_close!\n",
                    pager->frames[i].page_id, pager->frames[i].pin_count);
        }
    }
    pager_flush_all_dirty(pager);
    if (close(pager->file_descriptor) < 0) {
        LOG_ERR("Error closing db file in pager_close");
    }
    free(pager->frames);
    free(pager->arena);
    free(pager->hash_table);
    free(pager);
}

uint32_t get_unused_page_num(Pager *pager) {
    return pager->num_pages++;
}