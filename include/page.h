#ifndef PAGE
#define PAGE

#define PAGE_SIZE 16384 // 16kB
#define TABLE_MAX_PAGES 2097152
#define INVALID_PAGE_ID  UINT32_MAX
#define DEFAULT_POOL_FRAMES 32768      // 512 MB mặc định (override qua TINYDB_POOL_FRAMES)
#define DIRTY_WATERMARK_PCT 70        // Ngưỡng 70% dirty frames thì xả theo lô
#define INVALID_FRAME_ID UINT32_MAX
#define LOG_ERR(msg) fprintf(stderr, "[ERR] %s:%d (%s): %s\n", __FILE__, __LINE__, __func__, msg)

#endif