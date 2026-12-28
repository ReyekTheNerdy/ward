#include "ward/intern.h"

#include <string.h>

#define WARD_INTERN_MIN_BUCKETS ((size_t)16)

static uint64_t fnv1a_hash(const char *str, size_t len) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint8_t)str[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static size_t next_pow2(size_t n) {
    size_t p = WARD_INTERN_MIN_BUCKETS;
    while (p < n && p <= (SIZE_MAX >> 1)) {
        p <<= 1;
    }
    return p;
}

static int interner_grow_buckets(Interner *interner, size_t new_cap) {
    SymId *new_buckets = ARENA_NEW_ARRAY(interner->arena, SymId, new_cap);
    if (new_buckets == NULL) {
        return 0;
    }

    size_t mask = new_cap - 1;
    for (uint32_t i = 0; i < interner->count; i++) {
        SymId id = i + 1;
        size_t idx = (size_t)(interner->entries[i].hash & mask);
        while (new_buckets[idx] != SYM_INVALID) {
            idx = (idx + 1) & mask;
        }
        new_buckets[idx] = id;
    }

    interner->buckets = new_buckets;
    interner->bucket_cap = new_cap;
    return 1;
}

static int interner_grow_entries(Interner *interner, uint32_t new_cap) {
    InternEntry *new_entries =
        ARENA_NEW_ARRAY(interner->arena, InternEntry, new_cap);
    if (new_entries == NULL) {
        return 0;
    }
    if (interner->count > 0) {
        memcpy(new_entries, interner->entries,
               (size_t)interner->count * sizeof(InternEntry));
    }
    interner->entries = new_entries;
    interner->entries_cap = new_cap;
    return 1;
}

void interner_init(Interner *interner, Arena *arena, size_t initial_cap) {
    if (interner == NULL) {
        return;
    }
    interner->arena = arena;
    interner->entries = NULL;
    interner->count = 0;
    interner->entries_cap = 0;
    interner->buckets = NULL;
    interner->bucket_cap = 0;

    if (arena != NULL && initial_cap > 0) {
        size_t bcap = next_pow2(initial_cap * 2);
        (void)interner_grow_buckets(interner, bcap);
        uint32_t ecap =
            initial_cap > (size_t)UINT32_MAX ? UINT32_MAX : (uint32_t)initial_cap;
        if (ecap < 8) {
            ecap = 8;
        }
        (void)interner_grow_entries(interner, ecap);
    }
}

SymId interner_lookup(const Interner *interner, const char *str, size_t len) {
    if (interner == NULL || (str == NULL && len > 0) ||
        interner->bucket_cap == 0) {
        return SYM_INVALID;
    }

    uint64_t hash = fnv1a_hash(str, len);
    size_t mask = interner->bucket_cap - 1;
    size_t idx = (size_t)(hash & mask);

    while (interner->buckets[idx] != SYM_INVALID) {
        SymId id = interner->buckets[idx];
        const InternEntry *e = &interner->entries[id - 1];
        if (e->hash == hash && e->len == len &&
            (len == 0 || memcmp(e->str, str, len) == 0)) {
            return id;
        }
        idx = (idx + 1) & mask;
    }
    return SYM_INVALID;
}

SymId interner_intern(Interner *interner, const char *str, size_t len) {
    if (interner == NULL || interner->arena == NULL ||
        (str == NULL && len > 0)) {
        return SYM_INVALID;
    }

    if (interner->bucket_cap == 0) {
        if (!interner_grow_buckets(interner, WARD_INTERN_MIN_BUCKETS)) {
            return SYM_INVALID;
        }
    }

    uint64_t hash = fnv1a_hash(str, len);
    size_t mask = interner->bucket_cap - 1;
    size_t idx = (size_t)(hash & mask);

    while (interner->buckets[idx] != SYM_INVALID) {
        SymId id = interner->buckets[idx];
        const InternEntry *e = &interner->entries[id - 1];
        if (e->hash == hash && e->len == len &&
            (len == 0 || memcmp(e->str, str, len) == 0)) {
            return id;
        }
        idx = (idx + 1) & mask;
    }

    if (interner->count == UINT32_MAX) {
        return SYM_INVALID;
    }

    /* Maintain load factor <= 0.7 */
    if (((size_t)interner->count + 1) * 10 >= interner->bucket_cap * 7) {
        if (interner->bucket_cap > (SIZE_MAX >> 1)) {
            return SYM_INVALID;
        }
        if (!interner_grow_buckets(interner, interner->bucket_cap * 2)) {
            return SYM_INVALID;
        }
        mask = interner->bucket_cap - 1;
        idx = (size_t)(hash & mask);
        while (interner->buckets[idx] != SYM_INVALID) {
            idx = (idx + 1) & mask;
        }
    }

    if (interner->count == interner->entries_cap) {
        uint32_t new_cap =
            interner->entries_cap == 0
                ? 16
                : (interner->entries_cap > (UINT32_MAX >> 1)
                       ? UINT32_MAX
                       : interner->entries_cap * 2);
        if (new_cap <= interner->count) {
            return SYM_INVALID;
        }
        if (!interner_grow_entries(interner, new_cap)) {
            return SYM_INVALID;
        }
    }

    char *copy = arena_strndup(interner->arena, str, len);
    if (copy == NULL) {
        return SYM_INVALID;
    }

    uint32_t slot = interner->count++;
    interner->entries[slot].str = copy;
    interner->entries[slot].len = len;
    interner->entries[slot].hash = hash;

    SymId id = slot + 1;
    interner->buckets[idx] = id;
    return id;
}

SymId interner_intern_cstr(Interner *interner, const char *cstr) {
    if (cstr == NULL) {
        return SYM_INVALID;
    }
    return interner_intern(interner, cstr, strlen(cstr));
}

const char *interner_get(const Interner *interner, SymId id, size_t *out_len) {
    if (interner == NULL || id == SYM_INVALID || id > interner->count) {
        if (out_len != NULL) {
            *out_len = 0;
        }
        return NULL;
    }
    const InternEntry *e = &interner->entries[id - 1];
    if (out_len != NULL) {
        *out_len = e->len;
    }
    return e->str;
}

const char *interner_cstr(const Interner *interner, SymId id) {
    return interner_get(interner, id, NULL);
}

uint32_t interner_count(const Interner *interner) {
    return interner != NULL ? interner->count : 0;
}
