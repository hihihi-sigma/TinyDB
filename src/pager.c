#include "pager.h"
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#ifdef TINYDB_STATS
uint64_t g_stat_reads = 0, g_stat_writes = 0, g_stat_seeks = 0;
uint64_t g_stat_page_allocs = 0, g_stat_page_gets = 0;
uint64_t g_stat_cache_hits = 0, g_stat_evictions = 0;
#define STAT_INC(x) ((x)++)
#else
#define STAT_INC(x) ((void)0)
#endif

#define COALESCE_MAX_PAGES     16    // 256 KB staging buffer cho write coalescing
#define MAX_REF_SCORE_LEAF     3     // Clock-Sweep / Second-Chance nhiều mức bảo vệ internal nodes
#define MAX_REF_SCORE_INTERNAL 5
#define FLUSH_BATCH_TARGET     2048  // Xả theo lô 2048 trang nguội (~32 MB), bội số của WAL_STAGING_FRAMES

static inline int64_t pager_seek(int fd, int64_t offset, int origin) {
    STAT_INC(g_stat_seeks);
#ifdef _WIN32
    return _lseeki64(fd, offset, origin);
#else
    return (int64_t)lseek(fd, (off_t)offset, origin);
#endif
}

static inline uint8_t frame_max_ref_score(const BufferFrame *f) {
    /* Byte 0 của trang B+Tree là node_type (NODE_INTERNAL = 0, NODE_LEAF = 1) */
    return (((const uint8_t *)f->data)[0] == 0) ? MAX_REF_SCORE_INTERNAL : MAX_REF_SCORE_LEAF;
}

static ssize_t pager_pread(int fd, void *buf, size_t len, int64_t offset) {
    if (offset < 0) return -1;
    uint8_t *p = (uint8_t *)buf;
    size_t total = 0;

#ifdef _WIN32
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) return -1;

    while (total < len) {
        uint64_t cur = (uint64_t)offset + (uint64_t)total;
        OVERLAPPED ov;
        memset(&ov, 0, sizeof(ov));
        ov.Offset     = (DWORD)(cur & 0xFFFFFFFFULL);
        ov.OffsetHigh = (DWORD)(cur >> 32);

        size_t rem = len - total;
        DWORD to_read = rem > 0x7FFFFFFFUL ? 0x7FFFFFFFUL : (DWORD)rem;
        DWORD bytes_read = 0;

        if (!ReadFile(h, p + total, to_read, &bytes_read, &ov)) {
            if (GetLastError() == ERROR_HANDLE_EOF) break;
            return -1;
        }
        if (bytes_read == 0) break;
        STAT_INC(g_stat_reads);
        total += (size_t)bytes_read;
    }
    return (ssize_t)total;
#else
    while (total < len) {
        ssize_t n = pread(fd, p + total, len - total, (off_t)(offset + (int64_t)total));
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) break;
        STAT_INC(g_stat_reads);
        total += (size_t)n;
    }
    return (ssize_t)total;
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

static int cmp_flush_candidate_by_page_id(const void *a, const void *b) {
    const FlushCandidate *ca = (const FlushCandidate *)a;
    const FlushCandidate *cb = (const FlushCandidate *)b;
    if (ca->page_id < cb->page_id) return -1;
    if (ca->page_id > cb->page_id) return 1;
    return 0;
}

static const void *pager_lookup_clean_frame(void *ctx, uint32_t page_id) {
    const Pager *pager = (const Pager *)ctx;
    uint32_t fid = hash_lookup_fast(pager, page_id);
    if (fid != INVALID_FRAME_ID && pager->frames[fid].in_use && !pager->frames[fid].is_dirty) {
        return pager->frames[fid].data;
    }
    return NULL;
}

static void pager_maybe_checkpoint(Pager *pager) {
    if (!pager || !pager->wal || pager->in_transaction) return;
    if (pager->wal->num_frames >= WAL_AUTO_CHECKPOINT_FRAMES) {
        if (wal_checkpoint_with_lookup(pager->wal, pager->file_descriptor,
                                       pager_lookup_clean_frame, pager)) {
            uint64_t expected_len = (uint64_t)pager->num_pages * (uint64_t)PAGE_SIZE;
            if (expected_len > pager->file_length) {
                pager->file_length = expected_len;
            }
        } else {
            LOG_ERR("wal_checkpoint_with_lookup failed in pager_maybe_checkpoint");
        }
    }
}

static void pager_flush_dirty_batch(Pager *pager, bool only_unpinned) {
    if (!pager || pager->dirty_count == 0) return;

    uint32_t cap = pager->pool_capacity;
    uint32_t target = only_unpinned ? FLUSH_BATCH_TARGET : pager->dirty_count;
    if (target > pager->dirty_count) target = pager->dirty_count;

    FlushCandidate *cands = pager->flush_candidates;
    uint32_t count = 0;
    uint32_t start = pager->clock_hand;

    if (only_unpinned) {
        /* Vòng 1: Ưu tiên gom các trang bẩn đã nguội hẳn (ref_bit == 0) */
        for (uint32_t i = 0; i < cap && count < target; i++) {
            uint32_t fid = start + i;
            if (fid >= cap) fid -= cap;
            BufferFrame *f = &pager->frames[fid];
            if (f->in_use && f->is_dirty && f->pin_count == 0 && f->ref_bit == 0) {
                cands[count].page_id = f->page_id;
                cands[count].frame_id = fid;
                count++;
            }
        }
        /* Vòng 2: Chưa đủ lô -> lấy tiếp các trang bẩn còn ấm mức Leaf (1..3) */
        for (uint32_t i = 0; i < cap && count < target; i++) {
            uint32_t fid = start + i;
            if (fid >= cap) fid -= cap;
            BufferFrame *f = &pager->frames[fid];
            if (f->in_use && f->is_dirty && f->pin_count == 0 &&
                f->ref_bit > 0 && f->ref_bit <= MAX_REF_SCORE_LEAF) {
                cands[count].page_id = f->page_id;
                cands[count].frame_id = fid;
                count++;
            }
        }
        /* Vòng 3: Bất đắc dĩ mới xả tới Internal Nodes đang nóng (4..5) */
        for (uint32_t i = 0; i < cap && count < target; i++) {
            uint32_t fid = start + i;
            if (fid >= cap) fid -= cap;
            BufferFrame *f = &pager->frames[fid];
            if (f->in_use && f->is_dirty && f->pin_count == 0 && f->ref_bit > MAX_REF_SCORE_LEAF) {
                cands[count].page_id = f->page_id;
                cands[count].frame_id = fid;
                count++;
            }
        }
    } else {
        /* Xả toàn bộ trang bẩn (khi commit/begin/close) */
        for (uint32_t i = 0; i < cap && count < target; i++) {
            BufferFrame *f = &pager->frames[i];
            if (f->in_use && f->is_dirty) {
                cands[count].page_id = f->page_id;
                cands[count].frame_id = i;
                count++;
            }
        }
    }

    if (count > 0) {
        /* Sắp xếp tăng dần theo page_id trước khi đẩy xuống WAL */
        qsort(cands, count, sizeof(FlushCandidate), cmp_flush_candidate_by_page_id);

        for (uint32_t i = 0; i < count; i++) {
            pager->flush_page_ids[i] = cands[i].page_id;
            pager->flush_pages[i]    = pager->frames[cands[i].frame_id].data;
        }

        uint32_t commit_db_size = pager->in_transaction ? 0 : pager->num_pages;
        if (wal_append_frames(pager->wal, pager->flush_page_ids, pager->flush_pages, count, commit_db_size)) {
            for (uint32_t i = 0; i < count; i++) {
                BufferFrame *f = &pager->frames[cands[i].frame_id];
                if (f->is_dirty) {
                    f->is_dirty = false;
                    if (pager->dirty_count > 0) pager->dirty_count--;
                }
            }
            pager_maybe_checkpoint(pager);
        } else {
            LOG_ERR("wal_append_frames failed in pager_flush_dirty_batch");
        }
    }
}

/* --- Frame Acquisition & Multi-Chance Clock Eviction --- */

static uint32_t acquire_victim_frame(Pager *pager) {
    uint32_t cap = pager->pool_capacity;

    /* Chỉ quét tìm khung trống khi Buffer Pool thực sự chưa đầy */
    if (pager->used_frames < cap) {
        uint32_t hand = pager->clock_hand;
        for (uint32_t i = 0; i < cap; i++) {
            uint32_t fid = hand + i;
            if (fid >= cap) fid -= cap;
            if (!pager->frames[fid].in_use) {
                pager->clock_hand = (fid + 1 == cap) ? 0 : fid + 1;
                return fid;
            }
        }
    }

    /* Multi-chance Clock Sweep: cho phép ref_bit của cả trang bẩn giảm dần về 0 khi nguội */
    uint32_t max_steps = (MAX_REF_SCORE_INTERNAL + 2) * cap;
    for (uint32_t pass = 0; pass < max_steps; pass++) {
        uint32_t fid = pager->clock_hand;
        pager->clock_hand = (fid + 1 == cap) ? 0 : fid + 1;
        BufferFrame *f = &pager->frames[fid];

        if (f->pin_count > 0) continue;

        if (f->ref_bit > 0) {
            f->ref_bit--;
            continue;
        }

        if (f->is_dirty) continue;

        hash_remove(pager, f->page_id);
        f->in_use = false;
        f->page_id = INVALID_PAGE_ID;
        if (pager->used_frames > 0) pager->used_frames--;
        STAT_INC(g_stat_evictions);
        return fid;
    }

    /* Fallback: xả một lô trang bẩn nguội vào WAL rồi chọn victim */
    pager_flush_dirty_batch(pager, true);
    for (uint32_t i = 0; i < cap; i++) {
        uint32_t fid = (pager->clock_hand + i) % cap;
        BufferFrame *f = &pager->frames[fid];
        if (f->pin_count == 0 && !f->is_dirty) {
            pager->clock_hand = (fid + 1 == cap) ? 0 : fid + 1;
            hash_remove(pager, f->page_id);
            f->in_use = false;
            f->page_id = INVALID_PAGE_ID;
            if (pager->used_frames > 0) pager->used_frames--;
            STAT_INC(g_stat_evictions);
            return fid;
        }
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
    pager->used_frames = 0;

    pager->frames = calloc(cap, sizeof(BufferFrame));
    pager->arena = malloc((size_t)cap * PAGE_SIZE);
    /* Tăng hệ số bảng băm lên 4x để load factor <= 25%, giảm va chạm tuyến tính về ~1.0 probe */
    uint32_t hash_size = next_pow2(cap * 4);
    pager->hash_mask = hash_size - 1;
    pager->hash_table = malloc(hash_size * sizeof(HashEntry));

    pager->flush_candidates = malloc(cap * sizeof(FlushCandidate));
    pager->flush_page_ids   = malloc(cap * sizeof(uint32_t));
    pager->flush_pages      = malloc(cap * sizeof(void *));

    if (!pager->frames || !pager->arena || !pager->hash_table ||
        !pager->flush_candidates || !pager->flush_page_ids || !pager->flush_pages) {
        LOG_ERR("Cannot allocate Buffer Pool memory in pager_open");
        free(pager->frames);
        free(pager->arena);
        free(pager->hash_table);
        free(pager->flush_candidates);
        free(pager->flush_page_ids);
        free(pager->flush_pages);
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

    uint32_t recovered_db_size = 0;
    pager->wal = wal_open(filename, &recovered_db_size);
    if (pager->wal == NULL) {
        LOG_ERR("Cannot open WAL file in pager_open");
        free(pager->frames);
        free(pager->arena);
        free(pager->hash_table);
        free(pager->flush_candidates);
        free(pager->flush_page_ids);
        free(pager->flush_pages);
        free(pager);
        close(fd);
        return NULL;
    }

    /* Nếu WAL có giao dịch đã commit sau lần checkpoint gần nhất, cập nhật đúng số trang */
    if (recovered_db_size > 0) {
        pager->num_pages = recovered_db_size;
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
        uint8_t max_score = frame_max_ref_score(f);
        if (f->ref_bit < max_score) f->ref_bit++;
        return f->data;
    }

    /* Cache Miss */
    fid = acquire_victim_frame(pager);
    if (fid == INVALID_FRAME_ID) {
        LOG_ERR("acquire_victim_frame failed in pager_fetch_page");
        return NULL;
    }

    BufferFrame *f = &pager->frames[fid];
    uint32_t wal_frame_id = 0;
    uint32_t disk_pages = (uint32_t)(pager->file_length / PAGE_SIZE + (pager->file_length % PAGE_SIZE != 0));

    if (wal_find_frame(pager->wal, page_num, &wal_frame_id)) {
        /* 1. Trang này có bản mới hơn đang nằm trong .wal -> đọc từ .wal */
        if (!wal_read_frame(pager->wal, wal_frame_id, f->data)) {
            LOG_ERR("Error reading page from WAL in pager_fetch_page");
            return NULL;
        }
    } else if (page_num < disk_pages) {
        /* 2. Chưa bị sửa trong WAL -> đọc bản gốc từ file .db bằng 1 syscall */
        int64_t offset = (int64_t)page_num * (int64_t)PAGE_SIZE;
        ssize_t bytes_read = pager_pread(pager->file_descriptor, f->data, PAGE_SIZE, offset);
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
    f->ref_bit = (frame_max_ref_score(f) == MAX_REF_SCORE_INTERNAL) ? 2 : 1;
    f->in_use = true;
    pager->used_frames++;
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
    pager->used_frames++;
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

    if (is_dirty) {
        if (!f->is_dirty) {
            f->is_dirty = true;
            pager->dirty_count++;
        }
        if (frame_max_ref_score(f) == MAX_REF_SCORE_INTERNAL && f->ref_bit < 2) {
            f->ref_bit = 2;
        }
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
        BufferFrame *f = &pager->frames[fid];
        if (!f->is_dirty) return;

        const void *page_ptr = f->data;
        uint32_t commit_db_size = pager->in_transaction ? 0 : pager->num_pages;
        if (wal_append_frames(pager->wal, &page_num, &page_ptr, 1, commit_db_size)) {
            f->is_dirty = false;
            if (pager->dirty_count > 0) pager->dirty_count--;
            pager_maybe_checkpoint(pager);
        } else {
            LOG_ERR("wal_append_frames failed in pager_flush_page");
        }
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
    pager->used_frames = 0;
    pager->file_length = 0;
    pager->num_pages = 0;
    pager->in_transaction = 0;
    pager->tx_start_num_pages = 0;
    if (ftruncate(pager->file_descriptor, 0) < 0) {
        LOG_ERR("Error truncating db file in pager_reset_pool");
    }
    pager_seek(pager->file_descriptor, 0, SEEK_SET);

    if (pager->wal != NULL && !wal_reset(pager->wal)) {
        LOG_ERR("Error resetting WAL in pager_reset_pool");
    }
}

void pager_close(Pager *pager) {
    if (pager == NULL) return;
    if (pager->in_transaction) pager_rollback_tx(pager);
    for (uint32_t i = 0; i < pager->pool_capacity; i++) {
        if (pager->frames[i].in_use && pager->frames[i].pin_count > 0) {
            fprintf(stderr, "[PIN LEAK] page_id=%u still pinned (count=%u) at pager_close!\n",
                    pager->frames[i].page_id, pager->frames[i].pin_count);
        }
    }
    /* 1. Xả nốt các trang dirty trên RAM vào WAL */
    pager_flush_all_dirty(pager);

    /* 2. Checkpoint toàn bộ WAL về .db rồi đóng WAL sạch sẽ */
    if (pager->wal != NULL) {
        if (!wal_checkpoint_with_lookup(pager->wal, pager->file_descriptor,
                                        pager_lookup_clean_frame, pager)) {
            LOG_ERR("Final wal_checkpoint_with_lookup failed in pager_close");
        }
        wal_close(pager->wal);
        pager->wal = NULL;
    }

    if (close(pager->file_descriptor) < 0) {
        LOG_ERR("Error closing db file in pager_close");
    }
    free(pager->frames);
    free(pager->arena);
    free(pager->hash_table);
    free(pager->flush_candidates);
    free(pager->flush_page_ids);
    free(pager->flush_pages);
    free(pager);
}

uint32_t get_unused_page_num(Pager *pager) {
    return pager->num_pages++;
}

bool pager_begin_tx(Pager *pager) {
    if (!pager || pager->in_transaction) return false;
    if (pager->dirty_count > 0) {
        pager_flush_dirty_batch(pager, false);
        if (pager->dirty_count > 0) return false;
    }
    pager->in_transaction = true;
    pager->tx_start_num_pages = pager->num_pages;
    return true;
}

bool pager_commit_tx(Pager *pager) {
    if (!pager || !pager->in_transaction) return false;
    pager->in_transaction = false;
    if (pager->dirty_count > 0) {
        pager_flush_dirty_batch(pager, false);
        if (pager->dirty_count > 0) return false;
    } else if (pager->wal && pager->wal->num_frames > pager->wal->committed_num_frames) {
        void *p0 = pager_fetch_page(pager, 0);
        if (!p0) {
            return false;
        }
        uint32_t pid0 = 0;
        const void *pages_arr[1] = { p0 };
        bool ok = wal_append_frames(pager->wal, &pid0, pages_arr, 1, pager->num_pages);
        pager_unpin_page(pager, 0, false);
        if (!ok) {
            return false;
        }
        pager_maybe_checkpoint(pager);
    }
    return true;
}

static void pager_invalidate_page(Pager *pager, uint32_t page_id) {
    uint32_t fid = hash_lookup_fast(pager, page_id);
    if (fid != INVALID_FRAME_ID) {
        BufferFrame *f = &pager->frames[fid];
        if (f->is_dirty && pager->dirty_count > 0) pager->dirty_count--;
        if (f->in_use && pager->used_frames > 0) pager->used_frames--;
        hash_remove(pager, page_id);
        f->page_id = INVALID_PAGE_ID;
        f->pin_count = 0;
        f->is_dirty = false;
        f->ref_bit = 0;
        f->in_use = false;
    }
}

bool pager_rollback_tx(Pager *pager) {
    if (!pager || !pager->in_transaction) return false;
    if (pager->wal) {
        for (uint32_t i = 0; i < pager->wal->undo_count; i++) {
            pager_invalidate_page(pager, pager->wal->undo_log[i].page_id);
        }
    }
    for (uint32_t i = 0; i < pager->pool_capacity; i++) {
        BufferFrame *f = &pager->frames[i];
        if (f->in_use && (f->is_dirty || f->page_id >= pager->tx_start_num_pages)) {
            hash_remove(pager, f->page_id);
            f->page_id = INVALID_PAGE_ID;
            f->pin_count = 0;
            f->is_dirty = false;
            f->ref_bit = 0;
            f->in_use = false;
            if (pager->used_frames > 0) pager->used_frames--;
        }
    }
    pager->dirty_count = 0;
    if (pager->wal) {
        wal_rollback(pager->wal);
    }
    pager->num_pages = pager->tx_start_num_pages;
    pager->in_transaction = false;
    return true;
}