#include "hash_table.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

#define INITIAL_CAPACITY 16

struct hash_bucket
{
    const void *key;
    uint64_t hash;
    uint32_t index;
};

static size_t bucket_home(uint64_t hash, size_t mask)
{
    return (size_t)hash & mask;
}

static size_t find_bucket(const hash_table_t *table, const void *key, uint64_t hash)
{
    size_t mask = table->capacity - 1;
    size_t position = bucket_home(hash, mask);
    while (table->buckets[position].key != NULL)
    {
        const hash_bucket_t *bucket = &table->buckets[position];
        if (bucket->hash == hash && table->equal(bucket->key, key))
        {
            break;
        }
        position = (position + 1) & mask;
    }
    return position;
}

static int grow(hash_table_t *table)
{
    if (table->capacity > SIZE_MAX / sizeof(hash_bucket_t) / 2)
    {
        errno = EOVERFLOW;
        return -1;
    }
    size_t capacity = table->capacity == 0 ? INITIAL_CAPACITY : table->capacity * 2;
    hash_bucket_t *buckets = calloc(capacity, sizeof(*buckets));
    if (buckets == NULL)
    {
        return -1;
    }

    size_t mask = capacity - 1;
    for (size_t old_position = 0; old_position < table->capacity; ++old_position)
    {
        hash_bucket_t bucket = table->buckets[old_position];
        if (bucket.key != NULL)
        {
            size_t position = bucket_home(bucket.hash, mask);
            while (buckets[position].key != NULL)
            {
                position = (position + 1) & mask;
            }
            buckets[position] = bucket;
        }
    }
    free(table->buckets);
    table->buckets = buckets;
    table->capacity = capacity;
    return 0;
}

int hash_table_init(hash_table_t *table, hash_table_hash_fn hash, hash_table_equal_fn equal)
{
    hash_table_t empty = {.hash = hash, .equal = equal};
    *table = empty;
    return grow(table);
}

void hash_table_destroy(hash_table_t *table)
{
    free(table->buckets);
    hash_table_t empty = {0};
    *table = empty;
}

bool hash_table_find(const hash_table_t *table, const void *key, uint32_t *index)
{
    size_t position = find_bucket(table, key, table->hash(key));
    if (table->buckets[position].key == NULL)
    {
        return false;
    }
    *index = table->buckets[position].index;
    return true;
}

int hash_table_insert(hash_table_t *table, const void *key, uint32_t index)
{
    uint64_t hash = table->hash(key);
    size_t position = find_bucket(table, key, hash);
    if (table->buckets[position].key != NULL)
    {
        errno = EEXIST;
        return -1;
    }

    if (table->size >= table->capacity - table->capacity / 4)
    {
        if (grow(table) == -1)
        {
            return -1;
        }
        position = find_bucket(table, key, hash);
    }

    hash_bucket_t bucket = {.key = key, .hash = hash, .index = index};
    table->buckets[position] = bucket;
    ++table->size;
    return 0;
}

bool hash_table_remove(hash_table_t *table, const void *key)
{
    size_t hole = find_bucket(table, key, table->hash(key));
    if (table->buckets[hole].key == NULL)
    {
        return false;
    }

    size_t mask = table->capacity - 1;

    // Shift entries whose probe sequence crosses the hole, including across wraparound.
    for (size_t position = (hole + 1) & mask; table->buckets[position].key != NULL;
         position = (position + 1) & mask)
    {
        size_t home = bucket_home(table->buckets[position].hash, mask);
        if (((hole - home) & mask) < ((position - home) & mask))
        {
            table->buckets[hole] = table->buckets[position];
            hole = position;
        }
    }
    table->buckets[hole].key = NULL;
    --table->size;
    return true;
}
