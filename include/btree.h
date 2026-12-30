#ifndef BTREE
#define BTREE

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

typedef struct Table Table;
typedef struct Row Row;
typedef struct Cursor Cursor;

#include "pager.h"
#include "table.h"

#define LOG_ERR(msg) fprintf(stderr, "[ERR] %s:%d (%s): %s\n", __FILE__, __LINE__, __func__, msg)
#define INVALID_PAGE_NUM UINT32_MAX

typedef enum {
    NODE_INTERNAL,
    NODE_LEAF
} NodeTypeBTree;

// Common Node Header Layout (6 bytes)
#define NODE_TYPE_SIZE          sizeof(uint8_t)
#define NODE_TYPE_OFFSET        0
#define IS_ROOT_SIZE            sizeof(uint8_t)
#define IS_ROOT_OFFSET          (NODE_TYPE_OFFSET + NODE_TYPE_SIZE)
#define PARENT_POINTER_SIZE     sizeof(uint32_t)
#define PARENT_POINTER_OFFSET   (IS_ROOT_OFFSET + IS_ROOT_SIZE)
#define COMMON_NODE_HEADER_SIZE (NODE_TYPE_SIZE + IS_ROOT_SIZE + PARENT_POINTER_SIZE)

// Leaf Node Header Layout (12 bytes -> Total: 18 bytes, +2 bytes padding -> Keys start at 20)
#define LEAF_NODE_NUM_CELLS_SIZE    sizeof(uint32_t)
#define LEAF_NODE_NUM_CELLS_OFFSET  COMMON_NODE_HEADER_SIZE
#define LEAF_NODE_NEXT_LEAF_SIZE    sizeof(uint32_t)
#define LEAF_NODE_NEXT_LEAF_OFFSET  (LEAF_NODE_NUM_CELLS_OFFSET + LEAF_NODE_NUM_CELLS_SIZE)
#define LEAF_NODE_DATA_START_SIZE   sizeof(uint16_t)
#define LEAF_NODE_DATA_START_OFFSET (LEAF_NODE_NEXT_LEAF_OFFSET + LEAF_NODE_NEXT_LEAF_SIZE)
#define LEAF_NODE_DEAD_BYTES_SIZE   sizeof(uint16_t)
#define LEAF_NODE_DEAD_BYTES_OFFSET (LEAF_NODE_DATA_START_OFFSET + LEAF_NODE_DATA_START_SIZE)
#define LEAF_NODE_HEADER_SIZE       (LEAF_NODE_DEAD_BYTES_OFFSET + LEAF_NODE_DEAD_BYTES_SIZE) // = 18

// Slotted Leaf Node Body: [20B Header+Pad] [Keys: 4B*N] [Offsets: 2B*N] ... [Packed Values <--- 16384]
#define LEAF_NODE_KEYS_OFFSET       20u
#define LEAF_NODE_KEY_SIZE          sizeof(uint32_t)
#define LEAF_NODE_OFFSET_SIZE       sizeof(uint16_t)
#define LEAF_NODE_SLOT_OVERHEAD     (LEAF_NODE_KEY_SIZE + LEAF_NODE_OFFSET_SIZE) // 6B/cell ở đầu trang
#define LEAF_NODE_MAX_VALUE_SIZE    (2u + (USERNAME_SIZE - 1u) + (EMAIL_SIZE - 1u)) // 192B tối đa
#define LEAF_NODE_MAX_CELLS         ((PAGE_SIZE - LEAF_NODE_KEYS_OFFSET) / (LEAF_NODE_SLOT_OVERHEAD + 2u))

// Internal Node Header Layout (4 bytes -> Total = 10 bytes, +6 bytes padding -> Keys start at 16)
#define INTERNAL_NODE_NUM_KEYS_SIZE      sizeof(uint32_t)
#define INTERNAL_NODE_NUM_KEYS_OFFSET    COMMON_NODE_HEADER_SIZE
#define INTERNAL_NODE_HEADER_SIZE        (COMMON_NODE_HEADER_SIZE + INTERNAL_NODE_NUM_KEYS_SIZE)

// Internal Node Body Layout (SoA: [16B Header+Pad] [Keys: 4B * 2045] [Children: 4B * 2046])
#define INTERNAL_NODE_KEYS_OFFSET        16u
#define INTERNAL_NODE_KEY_SIZE           sizeof(uint32_t)
#define INTERNAL_NODE_CHILD_SIZE         sizeof(uint32_t)
#define INTERNAL_NODE_SPACE_FOR_CELLS    (PAGE_SIZE - INTERNAL_NODE_KEYS_OFFSET)
#define INTERNAL_NODE_MAX_CELLS          ((INTERNAL_NODE_SPACE_FOR_CELLS - INTERNAL_NODE_CHILD_SIZE) / (INTERNAL_NODE_KEY_SIZE + INTERNAL_NODE_CHILD_SIZE))
#define INTERNAL_NODE_CHILDREN_OFFSET    (INTERNAL_NODE_KEYS_OFFSET + INTERNAL_NODE_MAX_CELLS * INTERNAL_NODE_KEY_SIZE)

// ============================================================================
// Common & Shared Helpers
// ============================================================================

static inline NodeTypeBTree get_node_type(const void *node) {
    return (NodeTypeBTree)((const uint8_t *)node)[NODE_TYPE_OFFSET];
}

static inline void set_node_type(void *node, NodeTypeBTree type) {
    ((uint8_t *)node)[NODE_TYPE_OFFSET] = (uint8_t)type;
}

static inline bool is_node_root(const void *node) {
    return ((const uint8_t *)node)[IS_ROOT_OFFSET] != 0;
}

static inline void set_node_root(void *node, bool is_root) {
    ((uint8_t *)node)[IS_ROOT_OFFSET] = is_root ? 1 : 0;
}

static inline uint32_t *node_parent(void *node) {
    return (uint32_t *)((uint8_t *)node + PARENT_POINTER_OFFSET);
}

static inline uint32_t lower_bound_branchless(const uint32_t *keys, uint32_t n, uint32_t target) {
    uint32_t base = 0;
    uint32_t len = n;
    while (len > 1) {
        uint32_t half = len >> 1;
        base = (keys[base + half] < target) ? (base + half) : base;
        len -= half;
    }
    return base + (len > 0 && keys[base] < target);
}

// ============================================================================
// Leaf Node Inline Accessors (Slotted Page)
// ============================================================================

static inline uint32_t *leaf_node_num_cells(void *node) {
    return (uint32_t *)((uint8_t *)node + LEAF_NODE_NUM_CELLS_OFFSET);
}

static inline uint32_t *leaf_node_next_leaf(void *node) {
    return (uint32_t *)((uint8_t *)node + LEAF_NODE_NEXT_LEAF_OFFSET);
}

static inline uint16_t *leaf_node_data_start(void *node) {
    return (uint16_t *)((uint8_t *)node + LEAF_NODE_DATA_START_OFFSET);
}

static inline uint16_t *leaf_node_dead_bytes(void *node) {
    return (uint16_t *)((uint8_t *)node + LEAF_NODE_DEAD_BYTES_OFFSET);
}

static inline uint32_t *leaf_node_keys(void *node) {
    return (uint32_t *)((uint8_t *)node + LEAF_NODE_KEYS_OFFSET);
}

static inline uint32_t *leaf_node_key(void *node, uint32_t cell_num) {
    return leaf_node_keys(node) + cell_num;
}

static inline uint16_t *leaf_node_offsets(void *node) {
    return (uint16_t *)((uint8_t *)node + LEAF_NODE_KEYS_OFFSET +
                        (size_t)(*leaf_node_num_cells(node)) * LEAF_NODE_KEY_SIZE);
}

static inline uint32_t leaf_node_contiguous_free(void *node) {
    uint32_t front_end = LEAF_NODE_KEYS_OFFSET + (*leaf_node_num_cells(node)) * LEAF_NODE_SLOT_OVERHEAD;
    uint32_t data_start = *leaf_node_data_start(node);
    return (data_start > front_end) ? (data_start - front_end) : 0;
}

static inline void *leaf_node_value(void *node, uint32_t cell_num) {
    uint16_t off = leaf_node_offsets(node)[cell_num];
    return (uint8_t *)node + off;
}

static inline uint8_t bounded_str_len(const char *s, size_t max_len) {
    const char *end = (const char *)memchr(s, '\0', max_len);
    return end ? (uint8_t)(end - s) : (uint8_t)max_len;
}

static inline uint16_t packed_leaf_value_size(const Row *restrict src) {
    uint8_t ulen = bounded_str_len(src->username, USERNAME_SIZE - 1);
    uint8_t elen = bounded_str_len(src->email, EMAIL_SIZE - 1);
    return (uint16_t)(2u + ulen + elen);
}

static inline uint16_t leaf_packed_payload_len(const void *packed) {
    const uint8_t *p = (const uint8_t *)packed;
    return (uint16_t)(2u + p[0] + p[1]);
}

/* Ghi trực tiếp khi đã biết sẵn ulen và elen — không quét lại chuỗi */
static inline void serialize_leaf_raw(const Row *restrict src, uint8_t ulen, uint8_t elen, void *restrict dest) {
    uint8_t *dst = (uint8_t *)dest;
    dst[0] = ulen;
    dst[1] = elen;
    memcpy(dst + 2, src->username, ulen);
    memcpy(dst + 2 + ulen, src->email, elen);
}

static inline uint16_t serialize_leaf_value(const Row *restrict src, void *restrict dest) {
    uint8_t ulen = bounded_str_len(src->username, USERNAME_SIZE - 1);
    uint8_t elen = bounded_str_len(src->email, EMAIL_SIZE - 1);
    uint8_t *dst = (uint8_t *)dest;
    dst[0] = ulen;
    dst[1] = elen;
    memcpy(dst + 2, src->username, ulen);
    memcpy(dst + 2 + ulen, src->email, elen);
    return (uint16_t)(2u + ulen + elen);
}

static inline void deserialize_leaf_value(uint32_t id, const void *restrict src, Row *restrict dest) {
    const uint8_t *p = (const uint8_t *)src;
    uint8_t ulen = p[0];
    uint8_t elen = p[1];
    if (ulen >= USERNAME_SIZE) ulen = USERNAME_SIZE - 1;
    if (elen >= EMAIL_SIZE) elen = EMAIL_SIZE - 1;
    dest->id = id;
    memcpy(dest->username, p + 2, ulen);
    dest->username[ulen] = '\0';
    memcpy(dest->email, p + 2 + ulen, elen);
    dest->email[elen] = '\0';
}

// ============================================================================
// Internal Node Inline Accessors (SoA)
// ============================================================================

static inline uint32_t *internal_node_num_cells(void *node) {
    return (uint32_t *)((uint8_t *)node + INTERNAL_NODE_NUM_KEYS_OFFSET);
}

static inline uint32_t *internal_node_keys(void *node) {
    return (uint32_t *)((uint8_t *)node + INTERNAL_NODE_KEYS_OFFSET);
}

static inline uint32_t *internal_node_key(void *node, uint32_t cell_num) {
    return internal_node_keys(node) + cell_num;
}

static inline uint32_t *internal_node_children(void *node) {
    return (uint32_t *)((uint8_t *)node + INTERNAL_NODE_CHILDREN_OFFSET);
}

static inline uint32_t *internal_node_child(void *node, uint32_t child_num) {
    return internal_node_children(node) + child_num;
}

// ============================================================================
// B+Tree Operations (Implemented in btree.c)
// ============================================================================

uint32_t get_node_max_key(Table *table, void *node);
void initialize_leaf_node(void *node);
void leaf_node_compact(void *node);
void create_new_root(Table *table, uint32_t right_child_page_num);

bool leaf_node_find(Table *table, uint32_t page_num, uint32_t key, Cursor *cursor);
void leaf_node_insert(Cursor *cursor, uint32_t key, Row *row);
void leaf_node_split_and_insert(Cursor *cursor, uint32_t key, Row *row);

void internal_node_update_key_by_child(void *parent, uint32_t target_child_page, uint32_t new_key);
uint32_t internal_node_find_child(void *node, uint32_t key);
void initialize_internal_node(void *node);
void internal_node_key_update(void *node, uint32_t old_key, uint32_t new_key);
void internal_node_insert(Table *table, uint32_t page_num, uint32_t child_page_num);
bool internal_node_find(Table *table, uint32_t key, Cursor *cursor);
bool table_find(Table *table, uint32_t key, Cursor *cursor);
void internal_node_split_and_insert(Table *table, uint32_t parent_page_num, uint32_t child_page_num);
bool table_start(Table *table, Cursor *cursor);
void indent(uint32_t level);
void print_tree(Pager *pager, uint32_t page_num, uint32_t indentation_level);

#endif