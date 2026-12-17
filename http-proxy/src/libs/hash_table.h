#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint64_t (*hash_table_hash_fn)(const void *key);
typedef bool (*hash_table_equal_fn)(const void *left, const void *right);
typedef struct hash_bucket hash_bucket_t;

typedef struct
{
    hash_bucket_t *buckets;
    size_t capacity;
    size_t size;
    hash_table_hash_fn hash;
    hash_table_equal_fn equal;
} hash_table_t;

// Initializes an empty key-to-index table with caller-supplied hash and equality functions.
// Equal keys must produce the same hash.
int hash_table_init(hash_table_t *table, hash_table_hash_fn hash, hash_table_equal_fn equal);
void hash_table_destroy(hash_table_t *table);
bool hash_table_find(const hash_table_t *table, const void *key, uint32_t *index);

// Associates a new key with an index. Sets errno to EEXIST for a duplicate.
// The table borrows the key, which must stay valid and immutable while stored.
int hash_table_insert(hash_table_t *table, const void *key, uint32_t index);
bool hash_table_remove(hash_table_t *table, const void *key);
