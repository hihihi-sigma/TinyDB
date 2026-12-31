#include "wal.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#endif

#ifdef TINYDB_STATS
extern uint64_t g_stat_reads, g_stat_writes, g_stat_seeks;
#define STAT_INC(x) ((x)++)
#else
#define STAT_INC(x) ((void)0)
#endif

#define WAL_INITIAL_INDEX_CAP   4096 // Sức chứa ban đầu của bảng băm wal_index
#define WAL_STAGING_FRAMES      16   // Buffer trên Stack (~262 KB) để gộp 1 syscall write
#define WAL_CKPT_COALESCE_PAGES 64   // Gom tối đa 64 trang liền kề (1 MB) mỗi lần checkpoint

/* --- 1. Tương thích I/O đa nền tảng (Windows MSYS2 / POSIX) --- */

static inline int64_t wal_seek(int fd, int64_t offset, int origin) {
    STAT_INC(g_stat_seeks);
#ifdef _WIN32
    return _lseeki64(fd, offset, origin);
#else
    return (int64_t)lseek(fd, (off_t)offset, origin);
#endif
}

static inline void wal_sync_fd(int fd) {
#ifdef _WIN32
    _commit(fd);
#else
    fsync(fd);
#endif
}

static bool wal_pwrite(int fd, const void *buf, size_t len, int64_t offset) {
    if (offset < 0) return false;
    const uint8_t *p = (const uint8_t *)buf;
    size_t written = 0;

#ifdef _WIN32
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) return false;

    while (written < len) {
        uint64_t cur = (uint64_t)offset + (uint64_t)written;
        OVERLAPPED ov;
        memset(&ov, 0, sizeof(ov));
        ov.Offset     = (DWORD)(cur & 0xFFFFFFFFULL);
        ov.OffsetHigh = (DWORD)(cur >> 32);

        size_t rem = len - written;
        DWORD to_write = rem > 0x7FFFFFFFUL ? 0x7FFFFFFFUL : (DWORD)rem;
        DWORD bytes_written = 0;

        if (!WriteFile(h, p + written, to_write, &bytes_written, &ov) || bytes_written == 0) {
            return false;
        }
        STAT_INC(g_stat_writes);
        written += (size_t)bytes_written;
    }
    return true;
#else
    while (written < len) {
        ssize_t n = pwrite(fd, p + written, len - written, (off_t)(offset + (int64_t)written));
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        STAT_INC(g_stat_writes);
        written += (size_t)n;
    }
    return true;
#endif
}

static ssize_t wal_pread(int fd, void *buf, size_t len, int64_t offset) {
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

static ssize_t read_all_bytes(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t total = 0;

    while (total < len) {
        ssize_t n = read(fd, p + total, len - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) break; // Đã chạm cuối file (EOF)
        STAT_INC(g_stat_reads);
        total += (size_t)n;
    }
    return (ssize_t)total;
}

static void wal_checksum(const void *data, size_t len, uint32_t *in_out_s1, uint32_t *in_out_s2) {
    const uint32_t *p = (const uint32_t *)data;
    const uint32_t *end = p + (len / sizeof(uint32_t));
    uint32_t s1 = *in_out_s1;
    uint32_t s2 = *in_out_s2;

    while (p < end) {
        s1 += p[0] + s2;
        s2 += p[1] + s1;
        p += 2;
    }
    *in_out_s1 = s1;
    *in_out_s2 = s2;
}

static uint32_t wal_random_salt(void) {
    static uint64_t state = 0;
    if (state == 0) {
        state = (uint64_t)time(NULL) ^ ((uint64_t)clock() << 21) ^ (uintptr_t)&state;
    }
    state += 0x9E3779B97F4A7C15ULL;
    uint64_t z = state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    uint32_t res = (uint32_t)(z ^ (z >> 31));
    return res != 0 ? res : 0x9E3779B9U;
}

static bool wal_index_init(Wal *wal, uint32_t capacity) {
    wal->index_table = (WalIndexEntry *)malloc(sizeof(WalIndexEntry) * capacity);
    if (!wal->index_table) return false;

    wal->index_capacity = capacity;
    wal->index_count = 0;
    wal->index_mask = capacity - 1;

    for (uint32_t i = 0; i < capacity; i++) {
        wal->index_table[i].page_id = INVALID_PAGE_ID;
        wal->index_table[i].frame_id = 0;
    }
    return true;
}

static inline uint32_t wal_hash_page_id(uint32_t page_id) {
    return page_id * 2654435761u;
}

static bool wal_index_set(Wal *wal, uint32_t page_id, uint32_t frame_id) {
    // if 50% cap => double size
    if ((wal->index_count + 1) * 2 > wal->index_capacity) {
        uint32_t old_cap = wal->index_capacity;
        WalIndexEntry *old_table = wal->index_table;

        if (!wal_index_init(wal, old_cap * 2)) {
            wal->index_table = old_table;
            wal->index_capacity = old_cap;
            wal->index_mask = old_cap - 1;
            return false;
        }

        for (uint32_t i = 0; i < old_cap; i++) {
            if (old_table[i].page_id != INVALID_PAGE_ID) {
                uint32_t idx = wal_hash_page_id(old_table[i].page_id) & wal->index_mask;
                while (wal->index_table[idx].page_id != INVALID_PAGE_ID) {
                    idx = (idx + 1) & wal->index_mask;
                }
                wal->index_table[idx] = old_table[i];
                wal->index_count++;
            }
        }
        free(old_table);
    }

    uint32_t idx = wal_hash_page_id(page_id) & wal->index_mask;
    while (true) {
        if (wal->index_table[idx].page_id == INVALID_PAGE_ID) {
            wal->index_table[idx].page_id = page_id;
            wal->index_table[idx].frame_id = frame_id;
            wal->index_count++;
            return true;
        }
        if (wal->index_table[idx].page_id == page_id) {
            wal->index_table[idx].frame_id = frame_id;
            return true;
        }
        idx = (idx + 1) & wal->index_mask;
    }
}

bool wal_find_frame(const Wal *wal, uint32_t page_id, uint32_t *out_frame_id) {
    if (!wal || !wal->index_table || wal->index_count == 0) {
        return false;
    }

    uint32_t idx = wal_hash_page_id(page_id) & wal->index_mask;
    while (true) {
        uint32_t entry_page_id = wal->index_table[idx].page_id;
        if (entry_page_id == INVALID_PAGE_ID) {
            return false;
        }
        if (entry_page_id == page_id) {
            if (out_frame_id) {
                *out_frame_id = wal->index_table[idx].frame_id;
            }
            return true;
        }
        idx = (idx + 1) & wal->index_mask;
    }
}

static bool wal_write_header(Wal *wal) {
    WalFileHeader hdr;
    memset(&hdr, 0, sizeof(WalFileHeader));

    hdr.magic          = WAL_MAGIC;
    hdr.version        = WAL_VERSION;
    hdr.page_size      = PAGE_SIZE;
    hdr.checkpoint_seq = wal->checkpoint_seq;
    hdr.salt1          = wal->salt1;
    hdr.salt2          = wal->salt2;

    uint32_t s1 = 0;
    uint32_t s2 = 0;
    wal_checksum(&hdr, sizeof(WalFileHeader) - 2 * sizeof(uint32_t), &s1, &s2);

    hdr.checksum1 = s1;
    hdr.checksum2 = s2;

    if (!wal_pwrite(wal->fd, &hdr, sizeof(hdr), 0)) {
        return false;
    }

    wal->s1 = s1;
    wal->s2 = s2;
    return true;
}

static bool wal_recover(Wal *wal, uint32_t *out_db_size) {
    if (wal_seek(wal->fd, 0, SEEK_SET) != 0) return false;

    WalFileHeader hdr;
    memset(&hdr, 0, sizeof(WalFileHeader));
    if (read_all_bytes(wal->fd, &hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr)) return false;
    if (hdr.magic != WAL_MAGIC || hdr.version != WAL_VERSION || hdr.page_size != PAGE_SIZE) return false;

    uint32_t hdr_s1 = 0, hdr_s2 = 0;
    wal_checksum(&hdr, sizeof(WalFileHeader) - 2 * sizeof(uint32_t), &hdr_s1, &hdr_s2);
    if (hdr_s1 != hdr.checksum1 || hdr_s2 != hdr.checksum2) return false;

    wal->checkpoint_seq = hdr.checkpoint_seq;
    wal->salt1          = hdr.salt1;
    wal->salt2          = hdr.salt2;
    wal->s1             = hdr_s1;
    wal->s2             = hdr_s2;
    wal->num_frames     = 0;

    uint8_t *page_buf = (uint8_t *)calloc(1, PAGE_SIZE);
    if (!page_buf) return false;

    /* Bộ đệm tạm giữ các frame của giao dịch đang dở (chưa gặp db_size > 0) */
    uint32_t pending_cap = 64;
    uint32_t pending_count = 0;
    WalIndexEntry *pending = (WalIndexEntry *)malloc(sizeof(WalIndexEntry) * pending_cap);
    if (!pending) {
        free(page_buf);
        return false;
    }

    uint32_t run_s1 = hdr_s1;
    uint32_t run_s2 = hdr_s2;
    uint32_t num_frames = 0;
    uint32_t recovered_db_size = 0;

    while (true) {
        WalFrameHeader fhdr;
        if (read_all_bytes(wal->fd, &fhdr, sizeof(fhdr)) != (ssize_t)sizeof(fhdr)) break;
        if (fhdr.salt1 != wal->salt1 || fhdr.salt2 != wal->salt2) break;
        if (read_all_bytes(wal->fd, page_buf, PAGE_SIZE) != (ssize_t)PAGE_SIZE) break;

        uint32_t calc_s1 = run_s1;
        uint32_t calc_s2 = run_s2;
        wal_checksum(&fhdr, sizeof(WalFrameHeader) - 2 * sizeof(uint32_t), &calc_s1, &calc_s2);
        wal_checksum(page_buf, PAGE_SIZE, &calc_s1, &calc_s2);

        if (calc_s1 != fhdr.checksum1 || calc_s2 != fhdr.checksum2) {
            break; /* Sai checksum -> frame bị hỏng dữ liệu */
        }

        run_s1 = calc_s1;
        run_s2 = calc_s2;

        if (pending_count == pending_cap) {
            pending_cap *= 2;
            WalIndexEntry *tmp = (WalIndexEntry *)realloc(pending, sizeof(WalIndexEntry) * pending_cap);
            if (!tmp) {
                free(pending);
                free(page_buf);
                return false;
            }
            pending = tmp;
        }
        pending[pending_count].page_id = fhdr.page_id;
        pending[pending_count].frame_id = num_frames;
        pending_count++;

        if (fhdr.db_size > 0) {
            for (uint32_t i = 0; i < pending_count; i++) {
                if (!wal_index_set(wal, pending[i].page_id, pending[i].frame_id)) {
                    free(pending);
                    free(page_buf);
                    return false;
                }
            }
            pending_count = 0;
            wal->num_frames = num_frames + 1;
            wal->s1 = run_s1;
            wal->s2 = run_s2;
            recovered_db_size = fhdr.db_size;
        }
        num_frames++;
    }
    free(pending);
    free(page_buf);
    if (out_db_size) *out_db_size = recovered_db_size;
    return true;
}

bool wal_read_frame(const Wal *wal, uint32_t frame_id, void *out_page_data) {
    if (!wal || !out_page_data || frame_id >= wal->num_frames) {
        return false;
    }

    const uint64_t frame_total_size = (uint64_t)sizeof(WalFrameHeader) + PAGE_SIZE;
    const int64_t data_offset = (int64_t)sizeof(WalFileHeader)
                              + (int64_t)frame_id * (int64_t)frame_total_size
                              + (int64_t)sizeof(WalFrameHeader);

    return wal_pread(wal->fd, out_page_data, PAGE_SIZE, data_offset) == (ssize_t)PAGE_SIZE;
}

static void wal_index_remove(Wal *wal, uint32_t page_id) {
    if (!wal || !wal->index_table || wal->index_count == 0) {
        return;
    }

    uint32_t idx = wal_hash_page_id(page_id) & wal->index_mask;

    while (wal->index_table[idx].page_id != INVALID_PAGE_ID) {
        if (wal->index_table[idx].page_id == page_id) {
            uint32_t hole = idx;
            uint32_t next = (hole + 1) & wal->index_mask;

            /* Kéo lùi các phần tử bị đụng độ phía sau để không làm đứt chuỗi dò */
            while (wal->index_table[next].page_id != INVALID_PAGE_ID) {
                uint32_t natural = wal_hash_page_id(wal->index_table[next].page_id) & wal->index_mask;

                bool should_move = (hole < next)
                    ? (natural <= hole || natural > next)
                    : (natural <= hole && natural > next);

                if (should_move) {
                    wal->index_table[hole] = wal->index_table[next];
                    hole = next;
                }
                next = (next + 1) & wal->index_mask;
            }

            wal->index_table[hole].page_id = INVALID_PAGE_ID;
            wal->index_table[hole].frame_id = 0;
            wal->index_count--;
            return;
        }
        idx = (idx + 1) & wal->index_mask;
    }
}

static bool wal_record_undo(Wal *wal, uint32_t page_id) {
    uint32_t prev_frame = INVALID_PAGE_ID;
    wal_find_frame(wal, page_id, &prev_frame);

    if (wal->undo_count == wal->undo_cap) {
        uint32_t new_cap = wal->undo_cap ? wal->undo_cap * 2 : 64;
        WalUndoEntry *tmp = (WalUndoEntry *)realloc(wal->undo_log, sizeof(WalUndoEntry) * new_cap);
        if (!tmp) {
            return false;
        }
        wal->undo_log = tmp;
        wal->undo_cap = new_cap;
    }

    wal->undo_log[wal->undo_count].page_id = page_id;
    wal->undo_log[wal->undo_count].prev_frame_id = prev_frame;
    wal->undo_count++;
    return true;
}

bool wal_append_frames(
    Wal *wal,
    const uint32_t *page_ids,
    const void *const *pages,
    uint32_t count,
    uint32_t db_size
) {
    if (!wal || !page_ids || !pages || count == 0) {
        return false;
    }

    for (uint32_t i = 0; i < count; i++) {
        if (!pages[i]) {
            return false;
        }
    }

    /* 1. Tính vị trí frame hợp lệ tiếp theo (tự đè lên rác/frame chưa commit nếu có) */
    const uint64_t frame_total_size = (uint64_t)sizeof(WalFrameHeader) + PAGE_SIZE;
    int64_t cur_offset = (int64_t)sizeof(WalFileHeader)
                       + (int64_t)wal->num_frames * (int64_t)frame_total_size;

    /* 2. Gom tối đa WAL_STAGING_FRAMES (16 frames ~ 256 KB) trên stack để xuất 1 syscall write() */
    uint8_t staging[WAL_STAGING_FRAMES * (sizeof(WalFrameHeader) + PAGE_SIZE)];
    size_t staged_bytes = 0;
    uint32_t staged_count = 0;

    uint32_t cur_s1 = wal->s1;
    uint32_t cur_s2 = wal->s2;

    for (uint32_t i = 0; i < count; i++) {
        WalFrameHeader fhdr;
        fhdr.page_id = page_ids[i];
        fhdr.db_size = (i == count - 1) ? db_size : 0; /* Chỉ frame cuối mới chốt commit */
        fhdr.salt1   = wal->salt1;
        fhdr.salt2   = wal->salt2;

        /* Tính nối tiếp checksum từ frame trước qua 16B đầu fhdr + 16KB dữ liệu trang */
        wal_checksum(&fhdr, sizeof(WalFrameHeader) - 2 * sizeof(uint32_t), &cur_s1, &cur_s2);
        wal_checksum(pages[i], PAGE_SIZE, &cur_s1, &cur_s2);

        fhdr.checksum1 = cur_s1;
        fhdr.checksum2 = cur_s2;

        memcpy(staging + staged_bytes, &fhdr, sizeof(WalFrameHeader));
        staged_bytes += sizeof(WalFrameHeader);
        memcpy(staging + staged_bytes, pages[i], PAGE_SIZE);
        staged_bytes += PAGE_SIZE;
        staged_count++;

        if (staged_count == WAL_STAGING_FRAMES || i == count - 1) {
            if (!wal_pwrite(wal->fd, staging, staged_bytes, cur_offset)) {
                return false;
            }
            cur_offset += (int64_t)staged_bytes;
            staged_bytes = 0;
            staged_count = 0;
        }
    }

    /* 3. Ép xuống ổ đĩa vật lý nếu bật TINYDB_WAL_SYNC=1 */
    if (db_size > 0 && wal->sync_on_commit) {
        wal_sync_fd(wal->fd);
    }

    /* 4. Đĩa đã an toàn 100% -> Cập nhật bản đồ index_table và mốc trạng thái trên RAM */
    for (uint32_t i = 0; i < count; i++) {
        if (db_size == 0) {
            if (!wal_record_undo(wal, page_ids[i])) {
                return false;
            }
        }
        if (!wal_index_set(wal, page_ids[i], wal->num_frames + i)) {
            return false;
        }
    }

    wal->num_frames += count;
    wal->s1 = cur_s1;
    wal->s2 = cur_s2;

    if (db_size > 0) {
        wal_mark_committed(wal);
    }
    return true;
}

static int cmp_wal_entry_by_page_id(const void *a, const void *b) {
    const WalIndexEntry *ea = (const WalIndexEntry *)a;
    const WalIndexEntry *eb = (const WalIndexEntry *)b;
    if (ea->page_id < eb->page_id) return -1;
    if (ea->page_id > eb->page_id) return 1;
    return 0;
}

static void radix_sort_wal_entries(WalIndexEntry *arr, uint32_t n) {
    if (n <= 1) return;
    if (n <= 32) {
        for (uint32_t i = 1; i < n; i++) {
            WalIndexEntry key = arr[i];
            uint32_t j = i;
            while (j > 0 && arr[j - 1].page_id > key.page_id) {
                arr[j] = arr[j - 1];
                j--;
            }
            arr[j] = key;
        }
        return;
    }

    WalIndexEntry *tmp = (WalIndexEntry *)malloc(sizeof(WalIndexEntry) * n);
    if (!tmp) {
        qsort(arr, n, sizeof(WalIndexEntry), cmp_wal_entry_by_page_id);
        return;
    }

    uint32_t count[256];
    WalIndexEntry *src = arr;
    WalIndexEntry *dst = tmp;

    for (uint32_t shift = 0; shift < 32; shift += 8) {
        memset(count, 0, sizeof(count));
        bool already_sorted = true;
        uint32_t prev = 0;

        for (uint32_t i = 0; i < n; i++) {
            uint32_t pid = src[i].page_id;
            if (pid < prev) already_sorted = false;
            prev = pid;
            count[(pid >> shift) & 0xFFu]++;
        }
        if (already_sorted) break;

        uint32_t sum = 0;
        for (uint32_t b = 0; b < 256; b++) {
            uint32_t c = count[b];
            count[b] = sum;
            sum += c;
        }
        for (uint32_t i = 0; i < n; i++) {
            uint32_t b = (src[i].page_id >> shift) & 0xFFu;
            dst[count[b]++] = src[i];
        }

        WalIndexEntry *swap = src;
        src = dst;
        dst = swap;
    }

    if (src != arr) {
        memcpy(arr, src, sizeof(WalIndexEntry) * n);
    }
    free(tmp);
}

bool wal_checkpoint_with_lookup(Wal *wal, int db_fd, WalPageLookupFn lookup_fn, void *lookup_ctx) {
    if (!wal || db_fd < 0) {
        return false;
    }

    if (wal->num_frames == 0) {
        return true;
    }

    if (wal->index_count > 0) {
        const size_t frame_stride = sizeof(WalFrameHeader) + PAGE_SIZE;
        WalIndexEntry *sorted = (WalIndexEntry *)malloc(sizeof(WalIndexEntry) * wal->index_count);
        uint8_t *db_stage = (uint8_t *)malloc((size_t)WAL_CKPT_COALESCE_PAGES * PAGE_SIZE);
        if (!sorted || !db_stage) {
            free(sorted);
            free(db_stage);
            return false;
        }

        /* 1. Gom các entry hợp lệ từ index_table ra mảng liền kề và sort O(N) theo page_id */
        uint32_t n = 0;
        for (uint32_t i = 0; i < wal->index_capacity && n < wal->index_count; i++) {
            const WalIndexEntry *entry = &wal->index_table[i];
            if (entry->page_id != INVALID_PAGE_ID && entry->frame_id != INVALID_PAGE_ID) {
                sorted[n++] = *entry;
            }
        }
        radix_sort_wal_entries(sorted, n);

        /* 2. Zero-Copy: lấy thẳng địa chỉ từ Buffer Pool cho các trang còn sạch trên RAM */
        const void **page_ptrs = (const void **)calloc(n, sizeof(void *));
        uint32_t *miss_indices = (uint32_t *)malloc(n * sizeof(uint32_t));
        if (!page_ptrs || !miss_indices) {
            free(page_ptrs);
            free(miss_indices);
            free(sorted);
            free(db_stage);
            return false;
        }

        uint32_t miss_count = 0;
        for (uint32_t i = 0; i < n; i++) {
            if (lookup_fn) {
                page_ptrs[i] = lookup_fn(lookup_ctx, sorted[i].page_id);
            }
            if (!page_ptrs[i]) {
                miss_indices[miss_count++] = i;
            }
        }

        /* 3. Chỉ đọc bù từ file .wal cho các trang đã bị evict khỏi Buffer Pool */
        uint8_t *miss_arena = NULL;
        if (miss_count > 0) {
            miss_arena = (uint8_t *)malloc((size_t)miss_count * PAGE_SIZE);
            if (!miss_arena) {
                free(page_ptrs);
                free(miss_indices);
                free(sorted);
                free(db_stage);
                return false;
            }

            if (miss_count <= 32) {
                /* Ít trang thiếu -> đọc trực tiếp từng frame 16 KB để tránh quét dư cả file .wal */
                for (uint32_t m = 0; m < miss_count; m++) {
                    uint32_t idx = miss_indices[m];
                    uint32_t fid = sorted[idx].frame_id;
                    const int64_t data_off = (int64_t)sizeof(WalFileHeader)
                                           + (int64_t)fid * (int64_t)frame_stride
                                           + (int64_t)sizeof(WalFrameHeader);
                    uint8_t *dst = miss_arena + (size_t)m * PAGE_SIZE;
                    if (wal_pread(wal->fd, dst, PAGE_SIZE, data_off) != (ssize_t)PAGE_SIZE) {
                        free(miss_arena);
                        free(page_ptrs);
                        free(miss_indices);
                        free(sorted);
                        free(db_stage);
                        return false;
                    }
                    page_ptrs[idx] = dst;
                }
            } else {
                /* Nhiều trang thiếu -> quét tuần tự .wal theo từng khối 1 MB */
                uint32_t *frame_to_slot = (uint32_t *)malloc(sizeof(uint32_t) * wal->num_frames);
                uint8_t *wal_raw_stage = (uint8_t *)malloc((size_t)WAL_CKPT_COALESCE_PAGES * frame_stride);
                if (!frame_to_slot || !wal_raw_stage) {
                    free(frame_to_slot);
                    free(wal_raw_stage);
                    free(miss_arena);
                    free(page_ptrs);
                    free(miss_indices);
                    free(sorted);
                    free(db_stage);
                    return false;
                }
                memset(frame_to_slot, 0xFF, sizeof(uint32_t) * wal->num_frames);

                uint32_t min_fid = wal->num_frames;
                uint32_t max_fid = 0;
                for (uint32_t m = 0; m < miss_count; m++) {
                    uint32_t fid = sorted[miss_indices[m]].frame_id;
                    frame_to_slot[fid] = m;
                    page_ptrs[miss_indices[m]] = miss_arena + (size_t)m * PAGE_SIZE;
                    if (fid < min_fid) min_fid = fid;
                    if (fid > max_fid) max_fid = fid;
                }

                uint32_t f = min_fid;
                while (f <= max_fid) {
                    uint32_t batch = (max_fid - f) + 1u;
                    if (batch > WAL_CKPT_COALESCE_PAGES) batch = WAL_CKPT_COALESCE_PAGES;

                    const int64_t wal_off = (int64_t)sizeof(WalFileHeader) + (int64_t)f * (int64_t)frame_stride;
                    const size_t raw_bytes = (size_t)batch * frame_stride;
                    if (wal_pread(wal->fd, wal_raw_stage, raw_bytes, wal_off) != (ssize_t)raw_bytes) {
                        free(frame_to_slot);
                        free(wal_raw_stage);
                        free(miss_arena);
                        free(page_ptrs);
                        free(miss_indices);
                        free(sorted);
                        free(db_stage);
                        return false;
                    }

                    for (uint32_t k = 0; k < batch; k++) {
                        uint32_t slot = frame_to_slot[f + k];
                        if (slot != INVALID_PAGE_ID) {
                            memcpy(miss_arena + (size_t)slot * PAGE_SIZE,
                                   wal_raw_stage + (size_t)k * frame_stride + sizeof(WalFrameHeader),
                                   PAGE_SIZE);
                        }
                    }
                    f += batch;
                }
                free(frame_to_slot);
                free(wal_raw_stage);
            }
        }

        /* 4. Gom dải page_id liền kề (tối đa 64 trang = 1 MB) và ghi 1 lần pwrite sang .db */
        uint32_t i = 0;
        while (i < n) {
            uint32_t run_len = 1;
            while (i + run_len < n &&
                   run_len < WAL_CKPT_COALESCE_PAGES &&
                   sorted[i + run_len].page_id == sorted[i].page_id + run_len) {
                run_len++;
            }

            const int64_t db_offset = (int64_t)sorted[i].page_id * (int64_t)PAGE_SIZE;
            const size_t write_bytes = (size_t)run_len * PAGE_SIZE;
            const void *write_src = page_ptrs[i];

            if (run_len > 1) {
                for (uint32_t k = 0; k < run_len; k++) {
                    memcpy(db_stage + (size_t)k * PAGE_SIZE, page_ptrs[i + k], PAGE_SIZE);
                }
                write_src = db_stage;
            }

            if (!wal_pwrite(db_fd, write_src, write_bytes, db_offset)) {
                free(miss_arena);
                free(page_ptrs);
                free(miss_indices);
                free(sorted);
                free(db_stage);
                return false;
            }

            i += run_len;
        }

        free(miss_arena);
        free(page_ptrs);
        free(miss_indices);
        free(sorted);
        free(db_stage);
    }

    /* 5. Đồng bộ file .db xuống ổ cứng TRƯỚC KHI reset file .wal (nếu bật sync) */
    if (wal->sync_on_commit) {
        wal_sync_fd(db_fd);
    }

    /* 6. Đổi salt & tăng checkpoint_seq rồi ghi đè Header mới để vô hiệu hóa frame cũ */
    wal->checkpoint_seq++;
    wal->salt1++;
    wal->salt2 = wal->salt2 * 1664525u + 1013904223u;

    if (!wal_write_header(wal)) {
        return false;
    }
    if (wal->sync_on_commit) {
        wal_sync_fd(wal->fd);
    }

    /* 7. Xóa sạch bảng chỉ mục trên RAM, reset num_frames và đồng bộ mốc committed */
    memset(wal->index_table, 0xFF, sizeof(WalIndexEntry) * wal->index_capacity);
    wal->index_count = 0;
    wal->num_frames = 0;
    wal_mark_committed(wal);

    return true;
}

bool wal_checkpoint(Wal *wal, int db_fd) {
    return wal_checkpoint_with_lookup(wal, db_fd, NULL, NULL);
}

Wal *wal_open(const char *db_filename, uint32_t *out_db_size) {
    if (!db_filename) {
        return NULL;
    }
    if (out_db_size) {
        *out_db_size = 0;
    }

    Wal *wal = (Wal *)calloc(1, sizeof(Wal));
    if (!wal) {
        return NULL;
    }
    wal->fd = -1;

    /* 1. Tạo đường dẫn "<db_filename>.wal" */
    const size_t name_len = strlen(db_filename);
    wal->path = (char *)malloc(name_len + 5); /* ".wal" + '\0' */
    if (!wal->path) {
        wal_close(wal);
        return NULL;
    }
    memcpy(wal->path, db_filename, name_len);
    memcpy(wal->path + name_len, ".wal", 5);

    /* 2. Đọc biến môi trường TINYDB_WAL_SYNC=1 để bật/tắt fsync mỗi lần commit */
    const char *sync_env = getenv("TINYDB_WAL_SYNC");
    wal->sync_on_commit = (sync_env != NULL && strcmp(sync_env, "1") == 0);

    /* 3. Khởi tạo bảng băm chỉ mục trên RAM (kích thước lũy thừa của 2) */
    if (!wal_index_init(wal, WAL_INITIAL_INDEX_CAP)) {
        wal_close(wal);
        return NULL;
    }

    /* 4. Mở hoặc tạo mới file .wal ở chế độ nhị phân */
#ifdef _WIN32
    wal->fd = _open(wal->path, _O_RDWR | _O_CREAT | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
    wal->fd = open(wal->path, O_RDWR | O_CREAT, 0644);
#endif
    if (wal->fd < 0) {
        wal_close(wal);
        return NULL;
    }

    /* 5. Kiểm tra dung lượng file: file mới thì ghi Header, file cũ thì chạy Recover */
    const int64_t file_size = wal_seek(wal->fd, 0, SEEK_END);
    if (file_size < 0) {
        wal_close(wal);
        return NULL;
    }

    if (file_size == 0) {
        wal->checkpoint_seq = 1;
        wal->salt1 = wal_random_salt();
        wal->salt2 = wal_random_salt();
        wal->num_frames = 0;

        if (!wal_write_header(wal)) {
            wal_close(wal);
            return NULL;
        }
        if (wal->sync_on_commit) {
            wal_sync_fd(wal->fd);
        }
    } else {
        uint32_t recovered_db_size = 0;
        if (!wal_recover(wal, &recovered_db_size)) {
            wal_close(wal);
            return NULL;
        }
        if (out_db_size) {
            *out_db_size = recovered_db_size;
        }
    }

    wal_mark_committed(wal);
    return wal;
}

void wal_close(Wal *wal) {
    if (!wal) {
        return;
    }

    if (wal->fd >= 0) {
#ifdef _WIN32
        _close(wal->fd);
#else
        close(wal->fd);
#endif
        wal->fd = -1;
    }

    free(wal->path);
    free(wal->index_table);
    free(wal->undo_log);
    free(wal);
}

bool wal_reset(Wal *wal) {
    if (!wal || wal->fd < 0) {
        return false;
    }

    if (ftruncate(wal->fd, 0) < 0) {
        return false;
    }
    if (wal_seek(wal->fd, 0, SEEK_SET) < 0) {
        return false;
    }

    wal->checkpoint_seq = 1;
    wal->salt1 = wal_random_salt();
    wal->salt2 = wal_random_salt();
    wal->num_frames = 0;
    wal->index_count = 0;
    memset(wal->index_table, 0xFF, sizeof(WalIndexEntry) * wal->index_capacity);

    if (!wal_write_header(wal)) {
        return false;
    }
    if (wal->sync_on_commit) {
        wal_sync_fd(wal->fd);
    }
    wal_mark_committed(wal);
    return true;
}

void wal_mark_committed(Wal *wal) {
    if (!wal) {
        return;
    }
    wal->committed_num_frames = wal->num_frames;
    wal->committed_s1 = wal->s1;
    wal->committed_s2 = wal->s2;
    wal->undo_count = 0;
}

void wal_rollback(Wal *wal) {
    if (!wal) {
        return;
    }
    /* Duyệt ngược stack LIFO để hoàn tác wal->index_table về đúng trạng thái trước BEGIN */
    for (uint32_t i = wal->undo_count; i > 0; i--) {
        WalUndoEntry e = wal->undo_log[i - 1];
        if (e.prev_frame_id == INVALID_PAGE_ID) {
            wal_index_remove(wal, e.page_id);
        } else {
            wal_index_set(wal, e.page_id, e.prev_frame_id);
        }
    }
    wal->undo_count = 0;
    wal->num_frames = wal->committed_num_frames;
    wal->s1 = wal->committed_s1;
    wal->s2 = wal->committed_s2;
}