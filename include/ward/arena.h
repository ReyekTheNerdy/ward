#ifndef WARD_ARENA_H
#define WARD_ARENA_H

#include <stdalign.h>
#include <stddef.h>
#include <stdint.h>

#define WARD_ARENA_DEFAULT_CHUNK_SIZE ((size_t)65536)

typedef struct ArenaChunk ArenaChunk;

typedef struct Arena {
    ArenaChunk *head;
    ArenaChunk *current;
    size_t default_chunk_size;
    size_t total_allocated;
    size_t chunk_count;
} Arena;

void arena_init(Arena *arena, size_t default_chunk_size);
void *arena_alloc_aligned(Arena *arena, size_t size, size_t align);
void *arena_alloc(Arena *arena, size_t size);
void *arena_calloc(Arena *arena, size_t count, size_t elem_size, size_t align);
char *arena_strndup(Arena *arena, const char *s, size_t len);
void arena_reset(Arena *arena);
void arena_free_all(Arena *arena);

#define ARENA_NEW(arena, T)                                                    \
    ((T *)arena_calloc((arena), 1, sizeof(T), alignof(T)))

#define ARENA_NEW_ARRAY(arena, T, count)                                       \
    ((T *)arena_calloc((arena), (count), sizeof(T), alignof(T)))

#endif /* WARD_ARENA_H */
