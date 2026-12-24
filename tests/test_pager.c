#include "pager.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#define set_env_pool(val) _putenv_s("TINYDB_POOL_FRAMES", val)
#else
#define set_env_pool(val) setenv("TINYDB_POOL_FRAMES", val, 1)
#endif

static void write_pattern(void *page_data, uint32_t page_id, uint32_t salt) {
    uint32_t *arr = (uint32_t *)page_data;
    for (size_t i = 0; i < PAGE_SIZE / sizeof(uint32_t); i++) {
        arr[i] = (page_id * 1315423911u) ^ (uint32_t)i ^ salt;
    }
}

static void verify_pattern(const void *page_data, uint32_t page_id, uint32_t salt) {
    const uint32_t *arr = (const uint32_t *)page_data;
    for (size_t i = 0; i < PAGE_SIZE / sizeof(uint32_t); i++) {
        uint32_t expected = (page_id * 1315423911u) ^ (uint32_t)i ^ salt;
        if (arr[i] != expected) {
            fprintf(stderr, "DATA CORRUPTION at page %u, word %zu: got 0x%x, expected 0x%x\n",
                    page_id, i, arr[i], expected);
            assert(false);
        }
    }
}

static void test_eviction_and_coalescing(const char *db_path) {
    remove(db_path);
    set_env_pool("16");  // Ép Pool chỉ có 16 frames để kích hoạt Eviction liên tục

    Pager *pager = pager_open(db_path);
    assert(pager != NULL);
    assert(pager->pool_capacity == 16);

    const uint32_t TOTAL_PAGES = 120;

    /* 1. Tạo 120 trang mới (gấp 7.5 lần dung lượng RAM)
     * Kiểm tra: pager_new_page, 70% watermark batch flush, write coalescing, Clock eviction */
    for (uint32_t i = 0; i < TOTAL_PAGES; i++) {
        uint32_t pid = INVALID_PAGE_ID;
        void *buf = pager_new_page(pager, &pid);
        assert(buf != NULL);
        assert(pid == i);

        write_pattern(buf, pid, 0xABCDEF01u);
        assert(pager_unpin_page(pager, pid, true) == true);
    }

    /* 2. Đọc ngẫu nhiên và sửa một nửa số trang để kiểm tra Backward-Shift Deletion của Hash Table */
    for (uint32_t step = 0; step < 500; step++) {
        uint32_t pid = (step * 37) % TOTAL_PAGES;
        void *buf = pager_fetch_page(pager, pid);
        assert(buf != NULL);

        if (pid % 2 == 0) {
            verify_pattern(buf, pid, 0xABCDEF01u);
            assert(pager_unpin_page(pager, pid, false) == true);
        } else {
            // Ghi đè salt mới cho các trang lẻ
            write_pattern(buf, pid, 0x12345678u);
            assert(pager_unpin_page(pager, pid, true) == true);
        }
    }

    pager_close(pager);

    /* 3. Mở lại file DB từ đầu và xác minh toàn bộ 120 trang trên đĩa khớp 100% */
    pager = pager_open(db_path);
    assert(pager != NULL);
    assert(pager->num_pages == TOTAL_PAGES);

    for (uint32_t pid = 0; pid < TOTAL_PAGES; pid++) {
        void *buf = pager_fetch_page(pager, pid);
        assert(buf != NULL);
        uint32_t expected_salt = (pid % 2 == 0) ? 0xABCDEF01u : 0x12345678u;
        verify_pattern(buf, pid, expected_salt);
        assert(pager_unpin_page(pager, pid, false) == true);
    }

    pager_close(pager);
    remove(db_path);
    printf("[PASS] test_eviction_and_coalescing (120 pages in 16-frame pool)\n");
}

static void test_pool_exhaustion_protection(const char *db_path) {
    remove(db_path);
    set_env_pool("16");

    Pager *pager = pager_open(db_path);
    assert(pager != NULL);

    /* Ghim chặt toàn bộ 16 frames mà không unpin */
    for (uint32_t i = 0; i < 16; i++) {
        uint32_t pid;
        void *buf = pager_new_page(pager, &pid);
        assert(buf != NULL);
    }

    /* Xin trang thứ 17 khi 100% frames đang pinned -> phải trả về NULL an toàn thay vì crash */
    uint32_t overflow_pid;
    fprintf(stderr, "(Expecting [FATAL] Buffer Pool exhausted message below - this is intentional)\n");
    void *overflow_buf = pager_new_page(pager, &overflow_pid);
    assert(overflow_buf == NULL);

    /* Giải phóng 1 frame -> xin trang thứ 17 phải thành công trở lại */
    assert(pager_unpin_page(pager, 0, true) == true);
    overflow_buf = pager_new_page(pager, &overflow_pid);
    assert(overflow_buf != NULL);
    assert(pager_unpin_page(pager, overflow_pid, false) == true);

    /* Unpin nốt 15 frames còn lại để pager_close không báo PIN LEAK */
    for (uint32_t i = 1; i < 16; i++) {
        assert(pager_unpin_page(pager, i, false) == true);
    }

    pager_close(pager);
    remove(db_path);
    printf("[PASS] test_pool_exhaustion_protection\n");
}

int main(void) {
    const char *tmp_db = "test_buffer_pool.db";
    test_eviction_and_coalescing(tmp_db);
    test_pool_exhaustion_protection(tmp_db);

#ifdef TINYDB_STATS
    printf("Stats -> Reads: %llu, Writes: %llu, Seeks: %llu, Hits: %llu, Evictions: %llu\n",
           (unsigned long long)g_stat_reads,
           (unsigned long long)g_stat_writes,
           (unsigned long long)g_stat_seeks,
           (unsigned long long)g_stat_cache_hits,
           (unsigned long long)g_stat_evictions);
#endif
    return 0;
}