#include "test_harness.h"
#include "ward/arena.h"

#include <stdint.h>
#include <string.h>

TEST(test_arena_init_and_free_empty) {
    Arena arena;
    arena_init(&arena, 0);
    ASSERT_EQ_SIZE(arena.default_chunk_size, WARD_ARENA_DEFAULT_CHUNK_SIZE);
    ASSERT_EQ_SIZE(arena.total_allocated, 0);
    ASSERT_EQ_SIZE(arena.chunk_count, 0);
    ASSERT_NULL(arena.head);

    arena_free_all(&arena);
    arena_free_all(&arena); /* idempotent */
    ASSERT_NULL(arena.head);
    ASSERT_EQ_SIZE(arena.chunk_count, 0);
}

TEST(test_arena_basic_bump_alloc) {
    Arena arena;
    arena_init(&arena, 1024);

    int *a = arena_alloc(&arena, sizeof(int));
    int *b = arena_alloc(&arena, sizeof(int));
    ASSERT_NOT_NULL(a);
    ASSERT_NOT_NULL(b);
    ASSERT_NE_PTR(a, b);

    *a = 12345;
    *b = 67890;
    ASSERT_EQ_INT(*a, 12345);
    ASSERT_EQ_INT(*b, 67890);
    ASSERT_EQ_SIZE(arena.chunk_count, 1);

    arena_free_all(&arena);
}

TEST(test_arena_alignment) {
    Arena arena;
    arena_init(&arena, 1024);

    const size_t alignments[] = {1, 2, 4, 8, 16, 32, 64};
    size_t n = sizeof(alignments) / sizeof(alignments[0]);

    for (size_t i = 0; i < n; i++) {
        /* Force unaligned cursor before each aligned request. */
        uint8_t *pad = arena_alloc_aligned(&arena, 1, 1);
        ASSERT_NOT_NULL(pad);
        *pad = (uint8_t)(i + 1);

        size_t align = alignments[i];
        void *p = arena_alloc_aligned(&arena, align, align);
        ASSERT_NOT_NULL(p);
        ASSERT_EQ_UINT(((uintptr_t)p) % align, 0);
        memset(p, (int)(0xA0 + i), align);
    }

    /* Non-power-of-two alignments must be rejected. */
    ASSERT_NULL(arena_alloc_aligned(&arena, 16, 3));
    ASSERT_NULL(arena_alloc_aligned(&arena, 16, 6));

    arena_free_all(&arena);
}

TEST(test_arena_chunk_growth) {
    Arena arena;
    arena_init(&arena, 64);

    enum { COUNT = 32 };
    uint64_t *ptrs[COUNT];
    for (int i = 0; i < COUNT; i++) {
        ptrs[i] = ARENA_NEW(&arena, uint64_t);
        ASSERT_NOT_NULL(ptrs[i]);
        *ptrs[i] = (uint64_t)(i * 1000 + 7);
    }

    ASSERT_TRUE(arena.chunk_count > 1);

    for (int i = 0; i < COUNT; i++) {
        ASSERT_EQ_UINT(*ptrs[i], (uint64_t)(i * 1000 + 7));
    }

    arena_free_all(&arena);
}

TEST(test_arena_oversized_alloc) {
    Arena arena;
    arena_init(&arena, 64);

    uint8_t *small1 = arena_alloc(&arena, 16);
    ASSERT_NOT_NULL(small1);
    memset(small1, 0x11, 16);

    uint8_t *big = arena_alloc_aligned(&arena, 512, 64);
    ASSERT_NOT_NULL(big);
    ASSERT_EQ_UINT(((uintptr_t)big) % 64, 0);
    memset(big, 0x22, 512);

    uint8_t *small2 = arena_alloc(&arena, 16);
    ASSERT_NOT_NULL(small2);
    memset(small2, 0x33, 16);

    for (size_t i = 0; i < 16; i++) {
        ASSERT_EQ_UINT(small1[i], 0x11);
        ASSERT_EQ_UINT(small2[i], 0x33);
    }
    for (size_t i = 0; i < 512; i++) {
        ASSERT_EQ_UINT(big[i], 0x22);
    }

    arena_free_all(&arena);
}

TEST(test_arena_zero_size_alloc) {
    Arena arena;
    arena_init(&arena, 128);

    void *p = arena_alloc_aligned(&arena, 0, 16);
    ASSERT_NOT_NULL(p);
    ASSERT_EQ_UINT(((uintptr_t)p) % 16, 0);

    arena_free_all(&arena);
}

TEST(test_arena_calloc_and_overflow) {
    Arena arena;
    arena_init(&arena, 256);

    int32_t *arr = ARENA_NEW_ARRAY(&arena, int32_t, 16);
    ASSERT_NOT_NULL(arr);
    for (int i = 0; i < 16; i++) {
        ASSERT_EQ_INT(arr[i], 0);
    }

    /* Multiplication overflow must return NULL rather than wrapping. */
    ASSERT_NULL(arena_calloc(&arena, SIZE_MAX, 2, 8));

    arena_free_all(&arena);
}

TEST(test_arena_strndup) {
    Arena arena;
    arena_init(&arena, 128);

    const char *src = "hello_world_extra";
    char *copy = arena_strndup(&arena, src, 5);
    ASSERT_NOT_NULL(copy);
    ASSERT_STREQ(copy, "hello");

    char *empty = arena_strndup(&arena, src, 0);
    ASSERT_NOT_NULL(empty);
    ASSERT_STREQ(empty, "");

    arena_free_all(&arena);
}

TEST(test_arena_reset_and_reuse) {
    Arena arena;
    arena_init(&arena, 64);

    for (int i = 0; i < 20; i++) {
        uint64_t *v = ARENA_NEW(&arena, uint64_t);
        ASSERT_NOT_NULL(v);
        *v = (uint64_t)i;
    }

    size_t chunks_before = arena.chunk_count;
    ASSERT_TRUE(chunks_before > 1);

    arena_reset(&arena);
    ASSERT_EQ_SIZE(arena.total_allocated, 0);
    ASSERT_EQ_SIZE(arena.chunk_count, chunks_before);

    for (int i = 0; i < 20; i++) {
        uint64_t *v = ARENA_NEW(&arena, uint64_t);
        ASSERT_NOT_NULL(v);
        *v = (uint64_t)(i + 100);
        ASSERT_EQ_UINT(*v, (uint64_t)(i + 100));
    }

    /* Reused existing chunks without allocating new ones. */
    ASSERT_EQ_SIZE(arena.chunk_count, chunks_before);

    arena_free_all(&arena);
}

int main(void) {
    RUN_TEST(test_arena_init_and_free_empty);
    RUN_TEST(test_arena_basic_bump_alloc);
    RUN_TEST(test_arena_alignment);
    RUN_TEST(test_arena_chunk_growth);
    RUN_TEST(test_arena_oversized_alloc);
    RUN_TEST(test_arena_zero_size_alloc);
    RUN_TEST(test_arena_calloc_and_overflow);
    RUN_TEST(test_arena_strndup);
    RUN_TEST(test_arena_reset_and_reuse);
    return TEST_REPORT("arena");
}
