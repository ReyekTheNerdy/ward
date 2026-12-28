#ifndef WARD_INTERN_H
#define WARD_INTERN_H

#include "ward/arena.h"

#include <stddef.h>
#include <stdint.h>

typedef uint32_t SymId;

#define SYM_INVALID ((SymId)0)

typedef struct InternEntry {
    const char *str;
    size_t len;
    uint64_t hash;
} InternEntry;

typedef struct Interner {
    Arena *arena;
    InternEntry *entries;
    uint32_t count;
    uint32_t entries_cap;
    SymId *buckets;
    size_t bucket_cap;
} Interner;

void interner_init(Interner *interner, Arena *arena, size_t initial_cap);
SymId interner_intern(Interner *interner, const char *str, size_t len);
SymId interner_intern_cstr(Interner *interner, const char *cstr);
SymId interner_lookup(const Interner *interner, const char *str, size_t len);
const char *interner_get(const Interner *interner, SymId id, size_t *out_len);
const char *interner_cstr(const Interner *interner, SymId id);
uint32_t interner_count(const Interner *interner);

#endif /* WARD_INTERN_H */
