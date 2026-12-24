#ifndef BTREE
#define BTREE

#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
typedef struct Table Table;
typedef struct Row Row;
typedef struct Cursor Cursor;
#include "pager.h"
#define LOG_ERR(msg) fprintf(stderr, "[ERR] %s:%d (%s): %s\n", __FILE__, __LINE__, __func__, msg)
#define INVALID_PAGE_NUM UINT32_MAX 

typedef enum{
    NODE_INTERNAL,
    NODE_LEAF
}NodeTypeBTree;

// Common Node Header Layout (6 bytes)
#define NODE_TYPE_SIZE          sizeof(uint8_t)
#define NODE_TYPE_OFFSET        0
#define IS_ROOT_SIZE            sizeof(uint8_t)
#define IS_ROOT_OFFSET          (NODE_TYPE_OFFSET + NODE_TYPE_SIZE)
#define PARENT_POINTER_SIZE     sizeof(uint32_t)
#define PARENT_POINTER_OFFSET   (IS_ROOT_OFFSET + IS_ROOT_SIZE)
#define COMMON_NODE_HEADER_SIZE (NODE_TYPE_SIZE + IS_ROOT_SIZE + PARENT_POINTER_SIZE)

NodeTypeBTree get_node_type(void *node);
void set_node_type(void *node, NodeTypeBTree type);
bool is_node_root(void *node);
void set_node_root(void *node, bool is_root);
uint32_t *node_parent(void *node);

// Leaf Node Header Layout (8 bytes -> Total : 14 bytes)
#define LEAF_NODE_NUM_CELLS_SIZE   sizeof(uint32_t)
#define LEAF_NODE_NUM_CELLS_OFFSET COMMON_NODE_HEADER_SIZE
#define LEAF_NODE_NEXT_LEAF_SIZE   sizeof(uint32_t)
#define LEAF_NODE_NEXT_LEAF_OFFSET (LEAF_NODE_NUM_CELLS_OFFSET + LEAF_NODE_NUM_CELLS_SIZE)
#define LEAF_NODE_HEADER_SIZE      (COMMON_NODE_HEADER_SIZE + LEAF_NODE_NUM_CELLS_SIZE + LEAF_NODE_NEXT_LEAF_SIZE)

uint32_t *leaf_node_num_cells(void *node);
uint32_t *leaf_node_next_leaf(void *node);
void *leaf_node_cell(void *node, uint32_t cell_num);
uint32_t *leaf_node_key(void *node, uint32_t cell_num);
void *leaf_node_value(void *node, uint32_t cell_num);
uint32_t get_node_max_key(Table *table, void *node);
void initialize_leaf_node(void *node);
void create_new_root(Table *table, uint32_t right_child_page_num);

// Leaf Node Body Layout (Cell : 196 bytes -> Max: 20 cells)
#define LEAF_NODE_KEY_SIZE          sizeof(uint32_t)
#define LEAF_NODE_KEY_OFFSET        0
#define LEAF_NODE_VALUE_SIZE        ROW_SIZE
#define LEAF_NODE_VALUE_OFFSET      0
#define LEAF_NODE_CELL_SIZE         ROW_SIZE
#define LEAF_NODE_SPACE_FOR_CELLS   (PAGE_SIZE - LEAF_NODE_HEADER_SIZE)
#define LEAF_NODE_MAX_CELLS         (LEAF_NODE_SPACE_FOR_CELLS / LEAF_NODE_CELL_SIZE)
#define LEAF_NODE_RIGHT_SPLIT_COUNT (LEAF_NODE_MAX_CELLS / 2)
#define LEAF_NODE_LEFT_SPLIT_COUNT  ((LEAF_NODE_MAX_CELLS + 1) - LEAF_NODE_RIGHT_SPLIT_COUNT)

Cursor *leaf_node_find(Table *table, uint32_t page_num, uint32_t key);
void leaf_node_insert(Cursor *cursor, uint32_t key, Row *row);
void leaf_node_split_and_insert(Cursor *cursor, uint32_t key, Row *row);

// Internal Node Header Layout (8 bytes -> Total = 14 bytes)
#define INTERNAL_NODE_NUM_KEYS_SIZE      sizeof(uint32_t)
#define INTERNAL_NODE_NUM_KEYS_OFFSET    COMMON_NODE_HEADER_SIZE
#define INTERNAL_NODE_RIGHT_CHILD_SIZE   sizeof(uint32_t)
#define INTERNAL_NODE_RIGHT_CHILD_OFFSET (INTERNAL_NODE_NUM_KEYS_OFFSET + INTERNAL_NODE_NUM_KEYS_SIZE)
#define INTERNAL_NODE_HEADER_SIZE        (COMMON_NODE_HEADER_SIZE + INTERNAL_NODE_NUM_KEYS_SIZE + INTERNAL_NODE_RIGHT_CHILD_SIZE)

uint32_t *internal_node_num_cells(void *node);
uint32_t *internal_node_right_child(void *node);
uint32_t *internal_node_cell(void *node, uint32_t cell_num);
uint32_t *internal_node_child(void *node, uint32_t child_num);
uint32_t *internal_node_key(void *node, uint32_t cell_num);

// Internal Node Body Layout (Cell = 8 bytes -> Max 510 keys)
#define INTERNAL_NODE_KEY_SIZE        sizeof(uint32_t)
#define INTERNAL_NODE_CHILD_SIZE      sizeof(uint32_t)
#define INTERNAL_NODE_CELL_SIZE       (INTERNAL_NODE_CHILD_SIZE + INTERNAL_NODE_KEY_SIZE)
#define INTERNAL_NODE_SPACE_FOR_CELLS (PAGE_SIZE - INTERNAL_NODE_HEADER_SIZE)
#define INTERNAL_NODE_MAX_CELLS       (INTERNAL_NODE_SPACE_FOR_CELLS / INTERNAL_NODE_CELL_SIZE)

void internal_node_update_key_by_child(void *parent, uint32_t target_child_page, uint32_t new_key);
uint32_t internal_node_find_child(void *node, uint32_t key);
void initialize_internal_node(void *node);
void internal_node_key_update(void *node, uint32_t old_key, uint32_t new_key);
void internal_node_insert(Table *table, uint32_t page_num, uint32_t child_page_num);
Cursor *internal_node_find(Table *table, uint32_t page_num, uint32_t key);
Cursor *table_find(Table *table, uint32_t key);
void internal_node_split_and_insert(Table *table, uint32_t parent_page_num, uint32_t child_page_num);
Cursor *table_start(Table *table);
void indent(uint32_t level);
void print_tree(Pager *pager, uint32_t page_num, uint32_t indentation_level);



#endif
