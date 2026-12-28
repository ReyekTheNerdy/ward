#include "ward/arena.h"

#include <stdlib.h>
#include <string.h>

struct ArenaChunk {
    ArenaChunk *next;
    size_t cap;
    size_t used;
    uint8_t data[];
};

static int is_power_of_two(size_t x) {
    return x != 0 && (x & (x - 1)) == 0;
}

static ArenaChunk *arena_chunk_create(size_t cap) {
    if (cap > SIZE_MAX - sizeof(ArenaChunk)) {
        return NULL;
    }
    ArenaChunk *chunk = malloc(sizeof(ArenaChunk) + cap);
    if (chunk == NULL) {
        return NULL;
    }
    chunk->next = NULL;
    chunk->cap = cap;
    chunk->used = 0;
    return chunk;
}

static void *chunk_try_alloc(ArenaChunk *chunk, size_t size, size_t align) {
    uintptr_t cur = (uintptr_t)(chunk->data + chunk->used);
    uintptr_t mask = (uintptr_t)(align - 1);
    if (cur > UINTPTR_MAX - mask) {
        return NULL;
    }
    uintptr_t aligned = (cur + mask) & ~mask;
    size_t padding = (size_t)(aligned - cur);
    if (padding > chunk->cap - chunk->used) {
        return NULL;
    }
    if (size > chunk->cap - chunk->used - padding) {
        return NULL;
    }
    chunk->used += padding + size;
    return (void *)aligned;
}

void arena_init(Arena *arena, size_t default_chunk_size) {
    if (arena == NULL) {
        return;
    }
    arena->head = NULL;
    arena->current = NULL;
    arena->default_chunk_size =
        default_chunk_size > 0 ? default_chunk_size
                               : WARD_ARENA_DEFAULT_CHUNK_SIZE;
    arena->total_allocated = 0;
    arena->chunk_count = 0;
}

void *arena_alloc_aligned(Arena *arena, size_t size, size_t align) {
    if (arena == NULL) {
        return NULL;
    }
    if (align == 0) {
        align = alignof(max_align_t);
    }
    if (!is_power_of_two(align)) {
        return NULL;
    }
    if (size > SIZE_MAX - (align - 1)) {
        return NULL;
    }

    if (arena->current != NULL) {
        void *ptr = chunk_try_alloc(arena->current, size, align);
        if (ptr != NULL) {
            arena->total_allocated += size;
            return ptr;
        }
        /* Try subsequent chunks (e.g., reused after arena_reset). */
        for (ArenaChunk *next = arena->current->next; next != NULL;
             next = next->next) {
            ptr = chunk_try_alloc(next, size, align);
            if (ptr != NULL) {
                arena->current = next;
                arena->total_allocated += size;
                return ptr;
            }
        }
    }

    size_t min_needed = size + (align - 1);
    size_t cap = arena->default_chunk_size > 0 ? arena->default_chunk_size
                                               : WARD_ARENA_DEFAULT_CHUNK_SIZE;
    if (cap < min_needed) {
        cap = min_needed;
    }
    if (cap == 0) {
        cap = align;
    }

    ArenaChunk *chunk = arena_chunk_create(cap);
    if (chunk == NULL) {
        return NULL;
    }

    if (arena->head == NULL) {
        arena->head = chunk;
        arena->current = chunk;
    } else {
        chunk->next = arena->current->next;
        arena->current->next = chunk;
        arena->current = chunk;
    }
    arena->chunk_count++;

    void *ptr = chunk_try_alloc(chunk, size, align);
    if (ptr != NULL) {
        arena->total_allocated += size;
    }
    return ptr;
}

void *arena_alloc(Arena *arena, size_t size) {
    return arena_alloc_aligned(arena, size, alignof(max_align_t));
}

void *arena_calloc(Arena *arena, size_t count, size_t elem_size, size_t align) {
    if (count != 0 && elem_size > SIZE_MAX / count) {
        return NULL;
    }
    size_t total = count * elem_size;
    void *ptr = arena_alloc_aligned(arena, total, align);
    if (ptr != NULL && total > 0) {
        memset(ptr, 0, total);
    }
    return ptr;
}

char *arena_strndup(Arena *arena, const char *s, size_t len) {
    if (arena == NULL || (s == NULL && len > 0) || len == SIZE_MAX) {
        return NULL;
    }
    char *dst = arena_alloc_aligned(arena, len + 1, 1);
    if (dst == NULL) {
        return NULL;
    }
    if (len > 0) {
        memcpy(dst, s, len);
    }
    dst[len] = '\0';
    return dst;
}

void arena_reset(Arena *arena) {
    if (arena == NULL) {
        return;
    }
    for (ArenaChunk *c = arena->head; c != NULL; c = c->next) {
        c->used = 0;
    }
    arena->current = arena->head;
    arena->total_allocated = 0;
}

void arena_free_all(Arena *arena) {
    if (arena == NULL) {
        return;
    }
    ArenaChunk *c = arena->head;
    while (c != NULL) {
        ArenaChunk *next = c->next;
        free(c);
        c = next;
    }
    arena->head = NULL;
    arena->current = NULL;
    arena->total_allocated = 0;
    arena->chunk_count = 0;
}
