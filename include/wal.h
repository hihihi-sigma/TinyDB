#ifndef WAL
#define WAL

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "page.h"

#define WAL_MAGIC                  0x57414C31U // "WAL1"
#define WAL_VERSION                1
#define WAL_HEADER_SIZE            32          // 8 * uint32_t = 32 bytes
#define WAL_FRAME_HEADER_SIZE      24          // 6 * uint32_t = 24 bytes
#define WAL_FRAME_SIZE             (WAL_FRAME_HEADER_SIZE + PAGE_SIZE) // 16,408 bytes
#define WAL_AUTO_CHECKPOINT_FRAMES 8192        // ~16 MB thì tự động Checkpoint

/* Callback tra cứu trang sạch trực tiếp trong Buffer Pool (Zero-Copy) */
typedef const void *(*WalPageLookupFn)(void *ctx, uint32_t page_id);

typedef struct{
    uint32_t magic, version, page_size;
    uint32_t checkpoint_seq;
    uint32_t salt1, salt2;
    uint32_t checksum1, checksum2;
} WalFileHeader;

typedef struct{
    uint32_t page_id;
    uint32_t db_size;
    uint32_t salt1, salt2;
    uint32_t checksum1, checksum2;
} WalFrameHeader;

typedef struct{
    uint32_t page_id;
    uint32_t frame_id;
} WalIndexEntry;

typedef struct{
    uint32_t page_id;
    const uint8_t *data;
} WalCommitPage;

typedef struct{
    uint32_t page_id;
    uint32_t prev_frame_id;
} WalUndoEntry;

typedef struct {
    int            fd;               // File descriptor của file .wal
    char          *path;             // Đường dẫn "<db_filename>.wal"
    uint32_t       checkpoint_seq;
    uint32_t       salt1;
    uint32_t       salt2;
    uint32_t       s1;               // Trạng thái checksum dây chuyền hiện tại ở đuôi log
    uint32_t       s2;
    uint32_t       num_frames;       // Số frame hợp lệ đã commit hiện có trong .wal
    bool           sync_on_commit;   // true: gọi fsync/_commit mỗi lần commit (TINYDB_WAL_SYNC=1)

    /* Bảng chỉ mục trên RAM: tra cứu O(1) xem page_id có nằm trong .wal không */
    uint32_t       index_capacity;
    uint32_t       index_mask;
    uint32_t       index_count;      // Số trang duy nhất (unique page_id) đang có trong .wal
    WalIndexEntry *index_table;

    uint32_t       committed_num_frames;
    uint32_t       committed_s1;
    uint32_t       committed_s2;
    WalUndoEntry   *undo_log;
    uint32_t       undo_count;
    uint32_t       undo_cap;
} Wal;

Wal *wal_open(const char *db_filename, uint32_t *out_db_size);
bool wal_find_frame(const Wal *wal, uint32_t page_id, uint32_t *out_frame_id);
bool wal_read_frame(const Wal *wal, uint32_t frame_id, void *out_page_data);
bool wal_append_frames(
    Wal *wal,
    const uint32_t *page_ids,
    const void *const *pages,
    uint32_t count,
    uint32_t db_size
);
bool wal_checkpoint(Wal *wal, int db_fd);
bool wal_checkpoint_with_lookup(Wal *wal, int db_fd, WalPageLookupFn lookup_fn, void *lookup_ctx);
bool wal_reset(Wal *wal);
void wal_close(Wal *wal);
void wal_mark_committed(Wal *wal);
void wal_rollback(Wal *wal);


#endif