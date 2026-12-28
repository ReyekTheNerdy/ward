#include "test_harness.h"
#include "ward/arena.h"
#include "ward/intern.h"

#include <stdio.h>
#include <string.h>

TEST(test_intern_basic_and_dedup) {
    Arena arena;
    arena_init(&arena, 0);

    Interner interner;
    interner_init(&interner, &arena, 16);

    ASSERT_EQ_UINT(interner_count(&interner), 0);

    SymId a1 = interner_intern_cstr(&interner, "fn");
    SymId b1 = interner_intern_cstr(&interner, "comptime");
    SymId a2 = interner_intern_cstr(&interner, "fn");

    ASSERT_NE(a1, SYM_INVALID);
    ASSERT_NE(b1, SYM_INVALID);
    ASSERT_EQ_UINT(a1, a2);
    ASSERT_NE(a1, b1);
    ASSERT_EQ_UINT(interner_count(&interner), 2);

    size_t len = 999;
    const char *sa = interner_get(&interner, a1, &len);
    ASSERT_NOT_NULL(sa);
    ASSERT_EQ_SIZE(len, 2);
    ASSERT_STREQ(sa, "fn");

    const char *sb = interner_cstr(&interner, b1);
    ASSERT_STREQ(sb, "comptime");

    arena_free_all(&arena);
}

TEST(test_intern_slices_and_pointer_stability) {
    Arena arena;
    arena_init(&arena, 0);

    Interner interner;
    interner_init(&interner, &arena, 8);

    const char *src = "let alpha = beta;";
    SymId s_let = interner_intern(&interner, src, 3);
    SymId s_alpha = interner_intern(&interner, src + 4, 5);
    SymId s_let_cstr = interner_intern_cstr(&interner, "let");

    ASSERT_EQ_UINT(s_let, s_let_cstr);
    ASSERT_NE(s_let, s_alpha);
    ASSERT_STREQ(interner_cstr(&interner, s_let), "let");
    ASSERT_STREQ(interner_cstr(&interner, s_alpha), "alpha");

    /* Pointer to interned string must remain valid even across many resizes. */
    const char *alpha_ptr = interner_cstr(&interner, s_alpha);
    for (int i = 0; i < 100; i++) {
        char buf[32];
        int n = snprintf(buf, sizeof(buf), "sym_%d", i);
        ASSERT_TRUE(n > 0);
        SymId id = interner_intern(&interner, buf, (size_t)n);
        ASSERT_NE(id, SYM_INVALID);
    }
    ASSERT_EQ_PTR(interner_cstr(&interner, s_alpha), alpha_ptr);
    ASSERT_STREQ(alpha_ptr, "alpha");

    arena_free_all(&arena);
}

TEST(test_intern_empty_string_and_invalid_ids) {
    Arena arena;
    arena_init(&arena, 0);

    Interner interner;
    interner_init(&interner, &arena, 0);

    SymId empty1 = interner_intern(&interner, "", 0);
    SymId empty2 = interner_intern_cstr(&interner, "");
    ASSERT_NE(empty1, SYM_INVALID);
    ASSERT_EQ_UINT(empty1, empty2);

    size_t len = 42;
    const char *s = interner_get(&interner, empty1, &len);
    ASSERT_NOT_NULL(s);
    ASSERT_EQ_SIZE(len, 0);
    ASSERT_STREQ(s, "");

    /* Out-of-range and SYM_INVALID lookups return NULL safely. */
    len = 42;
    ASSERT_NULL(interner_get(&interner, SYM_INVALID, &len));
    ASSERT_EQ_SIZE(len, 0);
    ASSERT_NULL(interner_cstr(&interner, 9999));

    arena_free_all(&arena);
}

TEST(test_intern_lookup_does_not_insert) {
    Arena arena;
    arena_init(&arena, 0);

    Interner interner;
    interner_init(&interner, &arena, 8);

    ASSERT_EQ_UINT(interner_lookup(&interner, "Option", 6), SYM_INVALID);
    ASSERT_EQ_UINT(interner_count(&interner), 0);

    SymId opt = interner_intern_cstr(&interner, "Option");
    ASSERT_EQ_UINT(interner_lookup(&interner, "Option", 6), opt);
    ASSERT_EQ_UINT(interner_lookup(&interner, "Opt", 3), SYM_INVALID);
    ASSERT_EQ_UINT(interner_count(&interner), 1);

    arena_free_all(&arena);
}

TEST(test_intern_growth_and_rehash_many_symbols) {
    Arena arena;
    arena_init(&arena, 256);

    Interner interner;
    interner_init(&interner, &arena, 4);

    enum { N = 1000 };
    SymId ids[N];
    char buf[32];

    for (int i = 0; i < N; i++) {
        int n = snprintf(buf, sizeof(buf), "ident_%04d", i);
        ASSERT_TRUE(n > 0);
        ids[i] = interner_intern(&interner, buf, (size_t)n);
        ASSERT_NE(ids[i], SYM_INVALID);
    }

    ASSERT_EQ_UINT(interner_count(&interner), N);

    /* Re-interning all symbols returns identical IDs and exact strings. */
    for (int i = 0; i < N; i++) {
        int n = snprintf(buf, sizeof(buf), "ident_%04d", i);
        ASSERT_TRUE(n > 0);
        SymId again = interner_intern(&interner, buf, (size_t)n);
        ASSERT_EQ_UINT(again, ids[i]);
        ASSERT_EQ_UINT(interner_lookup(&interner, buf, (size_t)n), ids[i]);
        ASSERT_STREQ(interner_cstr(&interner, ids[i]), buf);
    }

    ASSERT_EQ_UINT(interner_count(&interner), N);

    arena_free_all(&arena);
}

int main(void) {
    RUN_TEST(test_intern_basic_and_dedup);
    RUN_TEST(test_intern_slices_and_pointer_stability);
    RUN_TEST(test_intern_empty_string_and_invalid_ids);
    RUN_TEST(test_intern_lookup_does_not_insert);
    RUN_TEST(test_intern_growth_and_rehash_many_symbols);
    return TEST_REPORT("intern");
}
