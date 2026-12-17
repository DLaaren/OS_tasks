#include "slot_pool.h"

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

struct slot
{
    uint32_t next;
    uint32_t previous;
    bool occupied;
};

int slot_pool_init(slot_pool_t *pool, size_t value_size, uint32_t capacity)
{
    if (value_size == 0 || capacity == 0)
    {
        errno = EINVAL;
        return -1;
    }

    slot_t *slots = calloc(capacity, sizeof(*slots));
    if (slots == NULL)
    {
        return -1;
    }
    unsigned char *values = calloc(capacity, value_size);
    if (values == NULL)
    {
        int error = errno;
        free(slots);
        errno = error;
        return -1;
    }

    for (uint32_t index = 0; index < capacity - 1; ++index)
    {
        slots[index].next = index + 1;
    }
    slots[capacity - 1].next = SLOT_POOL_NONE;
    slot_pool_t empty = {
        .slots = slots,
        .values = values,
        .value_size = value_size,
        .capacity = capacity,
        .used_head = SLOT_POOL_NONE,
    };
    *pool = empty;
    return 0;
}

void slot_pool_destroy(slot_pool_t *pool)
{
    free(pool->slots);
    free(pool->values);
    slot_pool_t empty = {0};
    *pool = empty;
}

uint32_t slot_pool_take(slot_pool_t *pool)
{
    if (pool->free_head == SLOT_POOL_NONE)
    {
        errno = ENOSPC;
        return SLOT_POOL_NONE;
    }

    uint32_t index = pool->free_head;
    slot_t *slot = &pool->slots[index];
    pool->free_head = slot->next;
    slot->occupied = true;
    slot->previous = SLOT_POOL_NONE;
    slot->next = pool->used_head;
    if (pool->used_head != SLOT_POOL_NONE)
    {
        pool->slots[pool->used_head].previous = index;
    }
    pool->used_head = index;
    return index;
}

void slot_pool_release(slot_pool_t *pool, uint32_t index)
{
    assert(index < pool->capacity);
    slot_t *slot = &pool->slots[index];
    assert(slot->occupied);

    if (slot->previous == SLOT_POOL_NONE)
    {
        pool->used_head = slot->next;
    }
    else
    {
        pool->slots[slot->previous].next = slot->next;
    }
    if (slot->next != SLOT_POOL_NONE)
    {
        pool->slots[slot->next].previous = slot->previous;
    }
    slot->occupied = false;
    slot->next = pool->free_head;
    pool->free_head = index;
}

uint32_t slot_pool_first(const slot_pool_t *pool)
{
    return pool->used_head;
}

uint32_t slot_pool_next(const slot_pool_t *pool, uint32_t index)
{
    assert(index < pool->capacity);
    const slot_t *slot = &pool->slots[index];
    assert(slot->occupied);
    return slot->next;
}

void *slot_pool_get(const slot_pool_t *pool, uint32_t index)
{
    if (index >= pool->capacity || !pool->slots[index].occupied)
    {
        return NULL;
    }
    return pool->values + index * pool->value_size;
}
