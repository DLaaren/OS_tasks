#pragma once

#include <stddef.h>
#include <stdint.h>

#define SLOT_POOL_NONE UINT32_MAX

typedef struct slot slot_t;

typedef struct
{
    slot_t *slots;
    unsigned char *values;
    size_t value_size;
    uint32_t capacity;
    uint32_t free_head;
    uint32_t used_head;
} slot_pool_t;

// Allocates all slots and their storage. Pass sizeof the stored type as value_size.
int slot_pool_init(slot_pool_t *pool, size_t value_size, uint32_t capacity);
void slot_pool_destroy(slot_pool_t *pool);

// Reserves a slot and returns its stable index.
// Returns SLOT_POOL_NONE on failure, with ENOSPC when the pool is full.
uint32_t slot_pool_take(slot_pool_t *pool);

// Returns an occupied slot to the pool for reuse.
void slot_pool_release(slot_pool_t *pool, uint32_t index);

// Starts iteration over occupied slots, or returns SLOT_POOL_NONE when the pool is empty.
uint32_t slot_pool_first(const slot_pool_t *pool);

// Advances to the next occupied slot, or returns SLOT_POOL_NONE at the end.
// Read the next index before releasing the current slot during iteration.
uint32_t slot_pool_next(const slot_pool_t *pool, uint32_t index);

// Returns the slot storage, or NULL for an invalid or vacant index.
// The address is stable until the slot is released.
void *slot_pool_get(const slot_pool_t *pool, uint32_t index);
