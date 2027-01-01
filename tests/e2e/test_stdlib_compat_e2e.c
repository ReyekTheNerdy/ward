#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "test_harness.h"
#include "ward/platform.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef WARD_BIN
#define WARD_BIN "build/san/bin/ward"
#endif

static const char *get_ward_bin(void) {
    const char *env = getenv("WARD_BIN");
    return (env != NULL && env[0] != '\0') ? env : WARD_BIN;
}

static int run_ward(const char *const *argv, char *out_buf, size_t out_size,
                    char *err_buf, size_t err_size) {
    int out_pipe[2];
    int err_pipe[2];
    if (pipe(out_pipe) != 0) {
        return -1;
    }
    if (pipe(err_pipe) != 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        close(err_pipe[0]);
        close(err_pipe[1]);
        return -1;
    }
    if (pid == 0) {
        close(out_pipe[0]);
        close(err_pipe[0]);
        (void)dup2(out_pipe[1], STDOUT_FILENO);
        (void)dup2(err_pipe[1], STDERR_FILENO);
        close(out_pipe[1]);
        close(err_pipe[1]);
        setenv("WARD_CC_FLAGS",
               "-fsanitize=address,undefined -fno-sanitize-recover=all", 1);
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }

    close(out_pipe[1]);
    close(err_pipe[1]);

    if (out_buf != NULL && out_size > 0) {
        size_t used = 0;
        out_buf[0] = '\0';
        char tmp[256];
        for (;;) {
            ssize_t n = read(out_pipe[0], tmp, sizeof(tmp));
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (n == 0) {
                break;
            }
            if (used + 1 < out_size) {
                size_t avail = out_size - 1 - used;
                size_t copy = (size_t)n < avail ? (size_t)n : avail;
                memcpy(out_buf + used, tmp, copy);
                used += copy;
                out_buf[used] = '\0';
            }
        }
    }
    close(out_pipe[0]);

    if (err_buf != NULL && err_size > 0) {
        size_t used = 0;
        err_buf[0] = '\0';
        char tmp[256];
        for (;;) {
            ssize_t n = read(err_pipe[0], tmp, sizeof(tmp));
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (n == 0) {
                break;
            }
            if (used + 1 < err_size) {
                size_t avail = err_size - 1 - used;
                size_t copy = (size_t)n < avail ? (size_t)n : avail;
                memcpy(err_buf + used, tmp, copy);
                used += copy;
                err_buf[used] = '\0';
            }
        }
    }
    close(err_pipe[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int run_wd_src(const char *src, bool check_only, char *out,
                      size_t out_sz, char *err, size_t err_sz) {
    char dir_tmpl[] = "/tmp/ward_stdc_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    if (dir == NULL) {
        return -1;
    }
    char path[256];
    (void)snprintf(path, sizeof(path), "%s/main.wd", dir);
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        (void)ward_plat_rm_rf(dir);
        return -1;
    }
    (void)fwrite(src, 1, strlen(src), f);
    fclose(f);

    const char *ward = get_ward_bin();
    const char *argv[] = {ward, check_only ? "check" : "run", path, NULL};
    int rc = run_ward(argv, out, out_sz, err, err_sz);
    (void)ward_plat_rm_rf(dir);
    return rc;
}

/* 1. Non-receiver `Self` in trait method signatures (`Eq`, `Clone`, bounded
 * `comptime T: Eq`, and non-object-safe `&dyn Eq` rejection). */
TEST(test_e2e_trait_non_receiver_self_and_object_safety) {
    char out[512];
    char err[2048];

    const char *src =
        "pub trait Eq {\n"
        "    fn eq(self: &Self, other: &Self) -> bool;\n"
        "}\n"
        "pub trait Clone {\n"
        "    fn clone(self: &Self) -> Self;\n"
        "}\n"
        "struct Num {\n"
        "    v: i32,\n"
        "}\n"
        "impl Eq for Num {\n"
        "    fn eq(self: &Self, other: &Self) -> bool {\n"
        "        return self.v == other.v;\n"
        "    }\n"
        "}\n"
        "impl Clone for Num {\n"
        "    fn clone(self: &Self) -> Self {\n"
        "        return Num { v: self.v };\n"
        "    }\n"
        "}\n"
        "fn are_equal(comptime T: Eq, a: &T, b: &T) -> bool {\n"
        "    return a.eq(b);\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let a: Num = Num { v: 21 };\n"
        "    let b: Num = a.clone();\n"
        "    if a.eq(&b) && are_equal(Num, &a, &b) {\n"
        "        return a.v + b.v;\n"
        "    }\n"
        "    return 1;\n"
        "}\n";

    int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "non-receiver Self failed (rc=%d):\n%s\n", rc, err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(err, "");

    /* Non-object-safe trait (`Eq`) must be rejected when used as `&dyn Eq` */
    const char *bad_dyn =
        "pub trait Eq {\n"
        "    fn eq(self: &Self, other: &Self) -> bool;\n"
        "}\n"
        "fn take(x: &dyn Eq) -> bool {\n"
        "    return false;\n"
        "}\n"
        "fn main() -> i32 { return 0; }\n";
    int bad_rc =
        run_wd_src(bad_dyn, true, out, sizeof(out), err, sizeof(err));
    ASSERT_NE(bad_rc, 0);
    ASSERT_STR_CONTAINS(err, "E0304");
}

/* 2. Direct trait method calls on primitive receivers (`x.hash()`, `(&x).hash()`,
 * `(7).hash()`, `a.eq(&b)` on primitives). */
TEST(test_e2e_primitive_trait_method_calls) {
    char out[512];
    char err[2048];

    const char *src =
        "pub trait Hash {\n"
        "    fn hash(self: &Self) -> u64;\n"
        "}\n"
        "pub trait Eq {\n"
        "    fn eq(self: &Self, other: &Self) -> bool;\n"
        "}\n"
        "impl Hash for i32 {\n"
        "    fn hash(self: &Self) -> u64 {\n"
        "        return *self as u64;\n"
        "    }\n"
        "}\n"
        "impl Eq for i32 {\n"
        "    fn eq(self: &Self, other: &Self) -> bool {\n"
        "        return *self == *other;\n"
        "    }\n"
        "}\n"
        "impl Hash for bool {\n"
        "    fn hash(self: &Self) -> u64 {\n"
        "        if *self { return 1; }\n"
        "        return 0;\n"
        "    }\n"
        "}\n"
        "fn hash_dyn(v: &dyn Hash) -> u64 {\n"
        "    return v.hash();\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let x: i32 = 20;\n"
        "    let y: i32 = 20;\n"
        "    let r: &i32 = &x;\n"
        "    let flag: bool = true;\n"
        "    let h1: u64 = x.hash();\n"
        "    let h2: u64 = r.hash();\n"
        "    let h3: u64 = hash_dyn(&x);\n"
        "    let h4: u64 = flag.hash();\n"
        "    let h5: u64 = (1 as i32).hash();\n"
        "    if x.eq(&y) && h1 == 20 && h2 == 20 && h3 == 20 {\n"
        "        return (h1 + h2 + h4 + h5) as i32;\n" /* 20 + 20 + 1 + 1 = 42 */
        "    }\n"
        "    return 1;\n"
        "}\n";

    int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "primitive trait methods failed (rc=%d):\n%s\n", rc,
                err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(err, "");
}

/* 3. `impl Trait for &str` (direct call, `&dyn Trait`, bounded `comptime`,
 * and `T.implements(Trait)`). */
TEST(test_e2e_impl_trait_for_ref_str_and_unit) {
    char out[512];
    char err[2048];

    const char *src =
        "pub trait Len {\n"
        "    fn byte_len(self: &Self) -> usize;\n"
        "}\n"
        "impl Len for &str {\n"
        "    fn byte_len(self: &Self) -> usize {\n"
        "        return (*self).len();\n"
        "    }\n"
        "}\n"
        "impl Len for () {\n"
        "    fn byte_len(self: &Self) -> usize {\n"
        "        return 0;\n"
        "    }\n"
        "}\n"
        "fn dyn_len(v: &dyn Len) -> usize {\n"
        "    return v.byte_len();\n"
        "}\n"
        "fn generic_len(comptime T: Len, v: &T) -> usize {\n"
        "    comptime assert(T.implements(Len), \"must impl Len\");\n"
        "    return v.byte_len();\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let s: &str = \"hello!\";\n" /* len 6 */
        "    let u: () = ();\n"
        "    let a: usize = s.byte_len();\n"
        "    let b: usize = dyn_len(&s);\n"
        "    let c: usize = generic_len(&str, &s);\n"
        "    let d: usize = u.byte_len();\n"
        "    let e: usize = generic_len((), &u);\n"
        "    if a == 6 && b == 6 && c == 6 && d == 0 && e == 0 {\n"
        "        return (a * 7) as i32;\n" /* 42 */
        "    }\n"
        "    return 1;\n"
        "}\n";

    int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "impl Trait for &str failed (rc=%d):\n%s\n", rc, err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(err, "");
}

/* 4. Literal `()` as a `comptime T: type` argument (including memoization with
 * `type Unit = ()` and type-generating functions). */
TEST(test_e2e_comptime_unit_type_arg) {
    char out[512];
    char err[2048];

    const char *src =
        "type Unit = ();\n"
        "fn size_of(comptime T: type) -> usize {\n"
        "    return T.size() as usize;\n"
        "}\n"
        "fn Box(comptime T: type) -> type {\n"
        "    return struct { val: T, tag: i32 };\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    comptime assert(Box(()) == Box(Unit), \"() and Unit memoize identically\");\n"
        "    let s: usize = size_of(());\n"
        "    let UnitBox = Box(());\n"
        "    let b: Box(()) = UnitBox { val: (), tag: 42 };\n"
        "    if s == 0 {\n"
        "        return b.tag;\n"
        "    }\n"
        "    return 1;\n"
        "}\n";

    int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "comptime () type arg failed (rc=%d):\n%s\n", rc, err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(err, "");
}

/* 5. Inherent & trait `impl` on concrete built-in `Option<T>` and `Result<T, E>`. */
TEST(test_e2e_impl_on_concrete_option_and_result) {
    char out[512];
    char err[2048];

    const char *src =
        "impl Option<i32> {\n"
        "    fn unwrap_or(self: &Self, fallback: i32) -> i32 {\n"
        "        match *self {\n"
        "            Some(v) => v,\n"
        "            None => fallback,\n"
        "        }\n"
        "    }\n"
        "}\n"
        "impl Result<i32, i32> {\n"
        "    fn ok_or_zero(self: &Self) -> i32 {\n"
        "        match *self {\n"
        "            Ok(v) => v,\n"
        "            Err(_) => 0,\n"
        "        }\n"
        "    }\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let o1: Option<i32> = Some(30);\n"
        "    let o2: Option<i32> = None;\n"
        "    let r1: Result<i32, i32> = Ok(10);\n"
        "    let r2: Result<i32, i32> = Err(99);\n"
        "    return o1.unwrap_or(0) + o2.unwrap_or(2) + r1.ok_or_zero() + r2.ok_or_zero();\n"
        "}\n"; /* 30 + 2 + 10 + 0 = 42 */

    int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "impl Option/Result failed (rc=%d):\n%s\n", rc, err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(err, "");
}

/* 6. Generic `impl(comptime ...)` on Option<T>, Result<T, E>, Option<&'a T>,
 * and &[T] with lifetimes, `as_ref`/`as_mut`, and Strategy A laziness. */
TEST(test_e2e_generic_impl_option_result_and_lifetimes) {
    char out[512];
    char err[2048];

    const char *src =
        "impl(comptime T: type) Option<T> {\n"
        "    pub fn is_some(self: &Self) -> bool {\n"
        "        return match self {\n"
        "            Some(_) => true,\n"
        "            None => false,\n"
        "        };\n"
        "    }\n"
        "    pub fn is_none(self: &Self) -> bool {\n"
        "        return !self.is_some();\n"
        "    }\n"
        "    pub fn as_ref(self: &Self) -> Option<&T> {\n"
        "        return match self {\n"
        "            Some(v) => Some(v),\n"
        "            None => None,\n"
        "        };\n"
        "    }\n"
        "    pub fn as_mut(self: &mut Self) -> Option<&mut T> {\n"
        "        return match self {\n"
        "            Some(v) => Some(v),\n"
        "            None => None,\n"
        "        };\n"
        "    }\n"
        "    pub fn unwrap_or(self: Self, fallback: T) -> T {\n"
        "        return match self {\n"
        "            Some(v) => v,\n"
        "            None => fallback,\n"
        "        };\n"
        "    }\n"
        "}\n"
        "impl<'a>(comptime T: type) Option<&'a T> {\n"
        "    pub fn copied(self: Self) -> Option<T> {\n"
        "        comptime assert(T.is_copy(), \"copied requires Copy T\");\n"
        "        return match self {\n"
        "            Some(r) => Some(*r),\n"
        "            None => None,\n"
        "        };\n"
        "    }\n"
        "}\n"
        "impl(comptime T: type, comptime E: type) Result<T, E> {\n"
        "    pub fn as_ref(self: &Self) -> Result<&T, &E> {\n"
        "        return match self {\n"
        "            Ok(v) => Ok(v),\n"
        "            Err(e) => Err(e),\n"
        "        };\n"
        "    }\n"
        "    pub fn unwrap_or(self: Self, fallback: T) -> T {\n"
        "        return match self {\n"
        "            Ok(v) => v,\n"
        "            Err(_) => fallback,\n"
        "        };\n"
        "    }\n"
        "}\n"
        "impl(comptime T: type) &[T] {\n"
        "    pub fn first_opt(self: &Self) -> Option<&T> {\n"
        "        if (*self).len() == 0 {\n"
        "            return None;\n"
        "        }\n"
        "        return Some(&(*self)[0]);\n"
        "    }\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    var o: Option<i32> = Some(10);\n"
        "    if let Some(p) = o.as_mut() {\n"
        "        *p = 20;\n"
        "    }\n"
        "    let c: i32 = o.as_ref().copied().unwrap_or(0);\n" /* 20 */
        "    let none_i32: Option<i32> = None;\n"
        "    if !none_i32.is_none() { return 1; }\n"
        "    let r: Result<i32, u8> = Ok(12);\n"
        "    let rr: i32 = match r.as_ref() {\n"
        "        Ok(p) => *p,\n"
        "        Err(_) => 0,\n"
        "    };\n" /* 12 */
        "    let arr: [i32; 2] = [10, 99];\n"
        "    let sl: &[i32] = &arr[..];\n"
        "    let f: i32 = sl.first_opt().copied().unwrap_or(0);\n" /* 10 */
        "    return c + rr + f;\n" /* 20 + 12 + 10 = 42 */
        "}\n";

    int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "generic impl Option/Result/lifetimes failed (rc=%d):\n%s\n",
                rc, err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(err, "");
}

/* 7. Cross-module generic `impl(comptime ...)` with `pub` and private method
 * visibility enforcement (`E0311`). */
TEST(test_e2e_generic_impl_cross_module_visibility) {
    char dir_tmpl[] = "/tmp/ward_gimpl_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char opt_path[256];
    char main_path[256];
    (void)snprintf(opt_path, sizeof(opt_path), "%s/opt_ext.wd", dir);
    (void)snprintf(main_path, sizeof(main_path), "%s/main.wd", dir);

    const char *opt_src =
        "pub trait MyEq {\n"
        "    fn my_eq(self: &Self, other: &Self) -> bool;\n"
        "}\n"
        "impl MyEq for i32 {\n"
        "    fn my_eq(self: &Self, other: &Self) -> bool {\n"
        "        return *self == *other;\n"
        "    }\n"
        "}\n"
        "impl(comptime T: type) Option<T> {\n"
        "    pub fn unwrap_or(self: Self, fallback: T) -> T {\n"
        "        return self.inner_unwrap(fallback);\n"
        "    }\n"
        "    fn inner_unwrap(self: Self, fallback: T) -> T {\n"
        "        return match self {\n"
        "            Some(v) => v,\n"
        "            None => fallback,\n"
        "        };\n"
        "    }\n"
        "}\n"
        "impl(comptime T: MyEq) MyEq for Option<T> {\n"
        "    fn my_eq(self: &Self, other: &Self) -> bool {\n"
        "        return match self {\n"
        "            Some(a) => match other {\n"
        "                Some(b) => a.my_eq(b),\n"
        "                None => false,\n"
        "            },\n"
        "            None => match other {\n"
        "                Some(_) => false,\n"
        "                None => true,\n"
        "            },\n"
        "        };\n"
        "    }\n"
        "}\n";

    FILE *f = fopen(opt_path, "wb");
    ASSERT_NOT_NULL(f);
    (void)fwrite(opt_src, 1, strlen(opt_src), f);
    fclose(f);

    /* Valid cross-module call to pub inherent + trait impl */
    {
        const char *main_src =
            "mod opt_ext;\n"
            "use opt_ext::MyEq;\n"
            "fn main() -> i32 {\n"
            "    let a: Option<i32> = Some(42);\n"
            "    let b: Option<i32> = Some(42);\n"
            "    if !a.my_eq(&b) { return 1; }\n"
            "    return a.unwrap_or(0);\n"
            "}\n";
        FILE *mf = fopen(main_path, "wb");
        ASSERT_NOT_NULL(mf);
        (void)fwrite(main_src, 1, strlen(main_src), mf);
        fclose(mf);

        char out[512];
        char err[2048];
        const char *ward = get_ward_bin();
        const char *argv[] = {ward, "run", main_path, NULL};
        int rc = run_ward(argv, out, sizeof(out), err, sizeof(err));
        if (rc != 42) {
            fprintf(stderr, "cross-mod generic impl failed (rc=%d):\n%s\n", rc,
                    err);
        }
        ASSERT_EQ_INT(rc, 42);
        ASSERT_STREQ(err, "");
    }

    /* Private method on generic impl in another module must fail with E0311 */
    {
        const char *bad_main =
            "mod opt_ext;\n"
            "fn main() -> i32 {\n"
            "    let a: Option<i32> = Some(42);\n"
            "    return a.inner_unwrap(0);\n"
            "}\n";
        FILE *mf = fopen(main_path, "wb");
        ASSERT_NOT_NULL(mf);
        (void)fwrite(bad_main, 1, strlen(bad_main), mf);
        fclose(mf);

        char out[512];
        char err[2048];
        const char *ward = get_ward_bin();
        const char *argv[] = {ward, "check", main_path, NULL};
        int rc = run_ward(argv, out, sizeof(out), err, sizeof(err));
        ASSERT_NE(rc, 0);
        ASSERT_STR_CONTAINS(err, "E0311");
    }

    (void)ward_plat_rm_rf(dir);
}

/* 8. Multi-trait bounds (`comptime K: Hash + Eq`), matching ward-std
 * `tests/repro/comptime_multi_trait_bound.wd`, plus cross-module qualified
 * multi-trait bounds and private trait rejection (`E0311`). */
TEST(test_e2e_comptime_multi_trait_bounds_and_cross_module) {
    /* Exact reproducer from ward-std tests/repro/comptime_multi_trait_bound.wd */
    {
        char out[512];
        char err[2048];
        const char *src =
            "extern \"C\" fn puts(s: *const u8) -> i32;\n"
            "trait Hash {\n"
            "    fn hash(self: &Self) -> u64;\n"
            "}\n"
            "trait Eq {\n"
            "    fn eq(self: &Self, other: &Self) -> bool;\n"
            "}\n"
            "impl Hash for i32 {\n"
            "    fn hash(self: &Self) -> u64 {\n"
            "        return *self as u64;\n"
            "    }\n"
            "}\n"
            "impl Eq for i32 {\n"
            "    fn eq(self: &Self, other: &Self) -> bool {\n"
            "        return *self == *other;\n"
            "    }\n"
            "}\n"
            "fn Pair(comptime K: Hash + Eq) -> type {\n"
            "    return struct {\n"
            "        key: K,\n"
            "        pub fn matches(self: &Self, other: &K) -> bool {\n"
            "            return self.key.hash() == other.hash() && self.key.eq(other);\n"
            "        }\n"
            "    };\n"
            "}\n"
            "type IntPair = Pair(i32);\n"
            "fn main() -> i32 {\n"
            "    let p: IntPair = IntPair { key: 42 };\n"
            "    let q: i32 = 42;\n"
            "    if !p.matches(&q) {\n"
            "        return 1;\n"
            "    }\n"
            "    unsafe {\n"
            "        puts(\"multi-trait ok\");\n"
            "    }\n"
            "    return 0;\n"
            "}\n";
        int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
        if (rc != 0) {
            fprintf(stderr, "multi-trait bound repro failed (rc=%d):\n%s\n", rc,
                    err);
        }
        ASSERT_EQ_INT(rc, 0);
        ASSERT_STREQ(out, "multi-trait ok\n");
        ASSERT_STREQ(err, "");
    }

    /* Cross-module qualified multi-trait bounds + private trait E0311 */
    {
        char dir_tmpl[] = "/tmp/ward_mbound_XXXXXX";
        char *dir = mkdtemp(dir_tmpl);
        ASSERT_NOT_NULL(dir);

        char traits_path[256];
        char main_path[256];
        (void)snprintf(traits_path, sizeof(traits_path), "%s/traits.wd", dir);
        (void)snprintf(main_path, sizeof(main_path), "%s/main.wd", dir);

        const char *traits_src =
            "pub trait Hash { fn hash(self: &Self) -> u64; }\n"
            "pub trait Eq { fn eq(self: &Self, other: &Self) -> bool; }\n"
            "trait Secret { fn secret(self: &Self) -> i32; }\n"
            "impl Hash for i32 { fn hash(self: &Self) -> u64 { return *self as u64; } }\n"
            "impl Eq for i32 { fn eq(self: &Self, other: &Self) -> bool { return *self == *other; } }\n"
            "impl Secret for i32 { fn secret(self: &Self) -> i32 { return *self; } }\n";

        FILE *tf = fopen(traits_path, "wb");
        ASSERT_NOT_NULL(tf);
        (void)fwrite(traits_src, 1, strlen(traits_src), tf);
        fclose(tf);

        /* Valid qualified multi-trait bound */
        {
            const char *main_src =
                "mod traits;\n"
                "fn check(comptime K: traits::Hash + traits::Eq, a: &K, b: &K) -> bool {\n"
                "    return a.hash() == b.hash() && a.eq(b);\n"
                "}\n"
                "fn main() -> i32 {\n"
                "    let x: i32 = 7;\n"
                "    let y: i32 = 7;\n"
                "    if check(i32, &x, &y) { return 42; }\n"
                "    return 1;\n"
                "}\n";
            FILE *mf = fopen(main_path, "wb");
            ASSERT_NOT_NULL(mf);
            (void)fwrite(main_src, 1, strlen(main_src), mf);
            fclose(mf);

            char out[512];
            char err[2048];
            const char *ward = get_ward_bin();
            const char *argv[] = {ward, "run", main_path, NULL};
            int rc = run_ward(argv, out, sizeof(out), err, sizeof(err));
            ASSERT_EQ_INT(rc, 42);
            ASSERT_STREQ(err, "");
        }

        /* Private second trait bound must fail with E0311 */
        {
            const char *bad_src =
                "mod traits;\n"
                "fn check(comptime K: traits::Hash + traits::Secret, a: &K) -> u64 {\n"
                "    return a.hash();\n"
                "}\n"
                "fn main() -> i32 {\n"
                "    let x: i32 = 7;\n"
                "    return check(i32, &x) as i32;\n"
                "}\n";
            FILE *mf = fopen(main_path, "wb");
            ASSERT_NOT_NULL(mf);
            (void)fwrite(bad_src, 1, strlen(bad_src), mf);
            fclose(mf);

            char out[512];
            char err[2048];
            const char *ward = get_ward_bin();
            const char *argv[] = {ward, "check", main_path, NULL};
            int rc = run_ward(argv, out, sizeof(out), err, sizeof(err));
            ASSERT_NE(rc, 0);
            ASSERT_STR_CONTAINS(err, "E0311");
        }

        (void)ward_plat_rm_rf(dir);
    }
}

/* 9. Repro #5: `return` inside `unsafe { ... }` within `comptime if`. */
TEST(test_e2e_unsafe_return_in_comptime_if) {
    char out[512];
    char err[2048];
    const char *src =
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "fn passthrough(comptime T: type, p: *const T) -> *const T {\n"
        "    comptime if (T.size() as usize) == 0 {\n"
        "        unsafe {\n"
        "            return p;\n"
        "        }\n"
        "    } else {\n"
        "        return p;\n"
        "    }\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let x: () = ();\n"
        "    let p: *const () = (&x) as *const ();\n"
        "    let q: *const () = passthrough((), p);\n"
        "    if (q as usize) != (p as usize) {\n"
        "        return 1;\n"
        "    }\n"
        "    unsafe { puts(\"unsafe return ok\"); }\n"
        "    return 0;\n"
        "}\n";
    int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
    if (rc != 0) {
        fprintf(stderr, "unsafe return in comptime if failed (rc=%d):\n%s\n",
                rc, err);
    }
    ASSERT_EQ_INT(rc, 0);
    ASSERT_STREQ(out, "unsafe return ok\n");
    ASSERT_STREQ(err, "");
}

/* 10. Repro #6: `let _ = expr;` wildcard discard with immediate drop and
 * immediate borrow release, plus use-after-move (`E0402`) when discarding a
 * non-Copy local. */
TEST(test_e2e_wildcard_underscore_immediate_drop_and_borrow_release) {
    /* Positive: repeated `let _`, immediate drop order, immediate `&mut` release */
    {
        char out[512];
        char err[2048];
        const char *src =
            "extern \"C\" fn puts(s: *const u8) -> i32;\n"
            "static mut TRACE: i32 = 0;\n"
            "struct DropLog { tag: i32 }\n"
            "impl DropLog {\n"
            "    fn drop(self: &mut Self) {\n"
            "        unsafe { TRACE = TRACE * 10 + self.tag; }\n"
            "    }\n"
            "}\n"
            "fn make_val(n: i32) -> i32 { return n + 1; }\n"
            "fn make_drop(t: i32) -> DropLog { return DropLog { tag: t }; }\n"
            "fn run_check() -> i32 {\n"
            "    let _ = make_val(1);\n"
            "    let _ = make_val(2);\n"
            "    var x: i32 = 10;\n"
            "    let _ = &mut x;\n" /* mutable borrow must end immediately */
            "    x = 20;\n"
            "    let _ = &mut x;\n"
            "    if x != 20 { return 1; }\n"
            "    let kept: DropLog = make_drop(3);\n"
            "    let _ = make_drop(1);\n" /* dropped immediately -> TRACE=1 */
            "    unsafe { if TRACE != 1 { return 2; } }\n"
            "    let moved: DropLog = make_drop(2);\n"
            "    let _ = moved;\n" /* moved and dropped immediately -> TRACE=12 */
            "    unsafe { if TRACE != 12 { return 3; } }\n"
            "    let _ = kept.tag;\n"
            "    return 0;\n" /* kept dropped on exit -> TRACE=123 */
            "}\n"
            "fn main() -> i32 {\n"
            "    let rc: i32 = run_check();\n"
            "    if rc != 0 { return rc; }\n"
            "    let tr: i32 = unsafe { TRACE };\n"
            "    if tr != 123 { return 4; }\n"
            "    unsafe { puts(\"wildcard ok\"); }\n"
            "    return 0;\n"
            "}\n";
        int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
        if (rc != 0) {
            fprintf(stderr, "wildcard discard failed (rc=%d):\n%s\n", rc, err);
        }
        ASSERT_EQ_INT(rc, 0);
        ASSERT_STREQ(out, "wildcard ok\n");
        ASSERT_STREQ(err, "");
    }

    /* Negative: moving a non-Copy local into `let _ = r;` then using `r` -> E0402 */
    {
        char out[512];
        char err[2048];
        const char *src =
            "struct Res { id: i32 }\n"
            "impl Res { fn drop(self: &mut Self) {} }\n"
            "fn main() -> i32 {\n"
            "    let r: Res = Res { id: 1 };\n"
            "    let _ = r;\n"
            "    return r.id;\n"
            "}\n";
        int rc = run_wd_src(src, true, out, sizeof(out), err, sizeof(err));
        ASSERT_NE(rc, 0);
        ASSERT_STR_CONTAINS(err, "E0402");
    }
}

/* 11. Repro #4: C11 ZST dangling deref without SIGSEGV. */
TEST(test_e2e_zst_dangling_deref_c11) {
    char out[512];
    char err[2048];
    const char *src =
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "struct Empty {}\n"
        "fn main() -> i32 {\n"
        "    let p: *mut Empty = (Empty.align() as usize) as *mut Empty;\n"
        "    let r: &mut Empty = unsafe { p as &mut Empty };\n"
        "    let _e: Empty = *r;\n"
        "    unsafe { puts(\"zst deref ok\"); }\n"
        "    return 0;\n"
        "}\n";
    int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
    if (rc != 0) {
        fprintf(stderr, "zst dangling deref failed (rc=%d):\n%s\n", rc, err);
    }
    ASSERT_EQ_INT(rc, 0);
    ASSERT_STREQ(out, "zst deref ok\n");
    ASSERT_STREQ(err, "");
}

/* 12. Repro #2: `Boxed(i32)::new(42)` associated function call directly on a
 * `comptime -> type` expression (including cross-module `m::Boxed(i32)::new`). */
TEST(test_e2e_comptime_type_call_assoc_fn) {
    {
        char out[512];
        char err[2048];
        const char *src =
            "extern \"C\" fn puts(s: *const u8) -> i32;\n"
            "fn Boxed(comptime T: type) -> type {\n"
            "    return struct {\n"
            "        val: T,\n"
            "        pub fn new(val: T) -> Self { return Self { val: val }; }\n"
            "        pub fn get(self: &Self) -> T { return self.val; }\n"
            "    };\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    let b: Boxed(i32) = Boxed(i32)::new(42);\n"
            "    if b.get() != 42 { return 1; }\n"
            "    unsafe { puts(\"assoc call ok\"); }\n"
            "    return 0;\n"
            "}\n";
        int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
        if (rc != 0) {
            fprintf(stderr, "type call assoc fn failed (rc=%d):\n%s\n", rc, err);
        }
        ASSERT_EQ_INT(rc, 0);
        ASSERT_STREQ(out, "assoc call ok\n");
        ASSERT_STREQ(err, "");
    }

    /* Cross-module `boxed::Boxed(i32)::new(42)` */
    {
        char dir_tmpl[] = "/tmp/ward_tcassoc_XXXXXX";
        char *dir = mkdtemp(dir_tmpl);
        ASSERT_NOT_NULL(dir);

        char mod_path[256];
        char main_path[256];
        (void)snprintf(mod_path, sizeof(mod_path), "%s/boxed.wd", dir);
        (void)snprintf(main_path, sizeof(main_path), "%s/main.wd", dir);

        const char *mod_src =
            "pub fn Boxed(comptime T: type) -> type {\n"
            "    return struct {\n"
            "        val: T,\n"
            "        pub fn new(val: T) -> Self { return Self { val: val }; }\n"
            "        pub fn get(self: &Self) -> T { return self.val; }\n"
            "    };\n"
            "}\n";
        const char *main_src =
            "mod boxed;\n"
            "fn main() -> i32 {\n"
            "    let b: boxed::Boxed(i32) = boxed::Boxed(i32)::new(42);\n"
            "    return b.get();\n"
            "}\n";

        FILE *f = fopen(mod_path, "wb");
        ASSERT_NOT_NULL(f);
        (void)fwrite(mod_src, 1, strlen(mod_src), f);
        fclose(f);
        FILE *mf = fopen(main_path, "wb");
        ASSERT_NOT_NULL(mf);
        (void)fwrite(main_src, 1, strlen(main_src), mf);
        fclose(mf);

        char out[512];
        char err[2048];
        const char *ward = get_ward_bin();
        const char *argv[] = {ward, "run", main_path, NULL};
        int rc = run_ward(argv, out, sizeof(out), err, sizeof(err));
        ASSERT_EQ_INT(rc, 42);
        ASSERT_STREQ(err, "");
        (void)ward_plat_rm_rf(dir);
    }
}

/* 13. Repro #3: nested `comptime -> type` helper call (`Slot(K, V).size()`)
 * inside another `comptime -> type` struct body. */
TEST(test_e2e_nested_comptime_type_call) {
    char out[512];
    char err[2048];
    const char *src =
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "fn Slot(comptime K: type, comptime V: type) -> type {\n"
        "    return struct {\n"
        "        key: K,\n"
        "        val: V,\n"
        "    };\n"
        "}\n"
        "fn Table(comptime K: type, comptime V: type) -> type {\n"
        "    return struct {\n"
        "        pub fn slot_size() -> usize {\n"
        "            return Slot(K, V).size() as usize;\n"
        "        }\n"
        "    };\n"
        "}\n"
        "type IntTable = Table(i32, u64);\n"
        "fn main() -> i32 {\n"
        "    if IntTable::slot_size() != 16 {\n"
        "        return 1;\n"
        "    }\n"
        "    unsafe { puts(\"nested type call ok\"); }\n"
        "    return 0;\n"
        "}\n";
    int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
    if (rc != 0) {
        fprintf(stderr, "nested comptime type call failed (rc=%d):\n%s\n", rc,
                err);
    }
    ASSERT_EQ_INT(rc, 0);
    ASSERT_STREQ(out, "nested type call ok\n");
    ASSERT_STREQ(err, "");
}

/* 14. Note #7: `&[T]` and `&mut [T]` slice types directly in expression
 * position (comptime type arguments & type reflection). */
TEST(test_e2e_slice_type_in_expression_position) {
    char out[512];
    char err[2048];
    const char *src =
        "fn size_of(comptime T: type) -> usize {\n"
        "    return T.size() as usize;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let a: usize = size_of(&[i32]);\n"
        "    let b: usize = size_of(&mut [u8]);\n"
        "    let c: usize = (&[i32]).size() as usize;\n"
        "    if a == 0 || a != b || a != c { return 1; }\n"
        "    return 42;\n"
        "}\n";
    int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "slice type in expr pos failed (rc=%d):\n%s\n", rc,
                err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(err, "");
}

/* 15. Repro #1: conditional trait impl `impl(comptime T: Eq) Eq for Boxed(T)`
 * on `comptime -> type` struct instantiations. */
TEST(test_e2e_conditional_trait_impl_on_comptime_struct) {
    char out[512];
    char err[2048];
    const char *src =
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "trait Eq {\n"
        "    fn eq(self: &Self, other: &Self) -> bool;\n"
        "}\n"
        "impl Eq for i32 {\n"
        "    fn eq(self: &Self, other: &Self) -> bool {\n"
        "        return *self == *other;\n"
        "    }\n"
        "}\n"
        "fn Boxed(comptime T: type) -> type {\n"
        "    return struct {\n"
        "        pub val: T,\n"
        "    };\n"
        "}\n"
        "impl(comptime T: Eq) Eq for Boxed(T) {\n"
        "    fn eq(self: &Self, other: &Self) -> bool {\n"
        "        return self.val.eq(&other.val);\n"
        "    }\n"
        "}\n"
        "type IntBox = Boxed(i32);\n"
        "fn main() -> i32 {\n"
        "    let a: IntBox = IntBox { val: 7 };\n"
        "    let b: IntBox = IntBox { val: 7 };\n"
        "    let c: IntBox = IntBox { val: 8 };\n"
        "    if !a.eq(&b) || a.eq(&c) { return 1; }\n"
        "    unsafe { puts(\"cond impl ok\"); }\n"
        "    return 0;\n"
        "}\n";
    int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
    if (rc != 0) {
        fprintf(stderr, "cond impl on comptime struct failed (rc=%d):\n%s\n", rc,
                err);
    }
    ASSERT_EQ_INT(rc, 0);
    ASSERT_STREQ(out, "cond impl ok\n");
    ASSERT_STREQ(err, "");
}

/* 16. Note #8: dot-call methods placing `comptime` parameters before `self`. */
TEST(test_e2e_comptime_before_self_dot_call) {
    char out[512];
    char err[2048];
    const char *src =
        "struct Arena { count: i32 }\n"
        "impl Arena {\n"
        "    fn alloc(comptime T: type, self: &mut Self, val: T) -> T {\n"
        "        self.count = self.count + 1;\n"
        "        return val;\n"
        "    }\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    var a: Arena = Arena { count: 0 };\n"
        "    let x: i32 = a.alloc(i32, 40);\n"
        "    let y: u8 = a.alloc(u8, 1);\n"
        "    return x + (y as i32) + (a.count - 1);\n" /* 40 + 1 + 1 = 42 */
        "}\n";
    int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "comptime before self dot-call failed (rc=%d):\n%s\n",
                rc, err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(err, "");
}

/* 17. Raw pointer types (`*const T` / `*mut T`) in comptime type arguments
 * and direct struct literals on `comptime -> type` calls (including cross-mod). */
TEST(test_e2e_raw_ptr_in_comptime_type_arg_and_type_call_struct_lit) {
    {
        char out[512];
        char err[2048];
        const char *src =
            "extern \"C\" fn puts(s: *const u8) -> i32;\n"
            "fn Boxed(comptime T: type) -> type {\n"
            "    return struct {\n"
            "        pub val: T,\n"
            "        pub fn new(v: T) -> Self { return Self { val: v }; }\n"
            "    };\n"
            "}\n"
            "fn main() -> i32 {\n"
            "    let x: u8 = 42;\n"
            "    let b: Boxed(*const u8) = Boxed(*const u8) { val: (&x) as *const u8 };\n"
            "    let c: Boxed(*const u8) = Boxed(*const u8)::new((&x) as *const u8);\n"
            "    let v1: u8 = unsafe { *b.val };\n"
            "    let v2: u8 = unsafe { *c.val };\n"
            "    if v1 != 42 || v2 != 42 { return 1; }\n"
            "    unsafe { puts(\"raw ptr type arg ok\"); }\n"
            "    return 0;\n"
            "}\n";
        int rc = run_wd_src(src, false, out, sizeof(out), err, sizeof(err));
        if (rc != 0) {
            fprintf(stderr, "raw ptr type arg e2e failed (rc=%d):\n%s\n", rc,
                    err);
        }
        ASSERT_EQ_INT(rc, 0);
        ASSERT_STREQ(out, "raw ptr type arg ok\n");
        ASSERT_STREQ(err, "");
    }

    /* Cross-module `boxed::Boxed(*mut i32) { val: ... }` */
    {
        char dir_tmpl[] = "/tmp/ward_rawptr_lit_XXXXXX";
        char *dir = mkdtemp(dir_tmpl);
        ASSERT_NOT_NULL(dir);

        char mod_path[256];
        char main_path[256];
        (void)snprintf(mod_path, sizeof(mod_path), "%s/boxed.wd", dir);
        (void)snprintf(main_path, sizeof(main_path), "%s/main.wd", dir);

        const char *mod_src =
            "pub fn Boxed(comptime T: type) -> type {\n"
            "    return struct {\n"
            "        pub val: T,\n"
            "    };\n"
            "}\n";
        const char *main_src =
            "mod boxed;\n"
            "fn main() -> i32 {\n"
            "    var x: i32 = 42;\n"
            "    let b: boxed::Boxed(*mut i32) = boxed::Boxed(*mut i32) { val: (&mut x) as *mut i32 };\n"
            "    return unsafe { *b.val };\n"
            "}\n";

        FILE *f = fopen(mod_path, "wb");
        ASSERT_NOT_NULL(f);
        (void)fwrite(mod_src, 1, strlen(mod_src), f);
        fclose(f);
        FILE *mf = fopen(main_path, "wb");
        ASSERT_NOT_NULL(mf);
        (void)fwrite(main_src, 1, strlen(main_src), mf);
        fclose(mf);

        char out[512];
        char err[2048];
        const char *ward = get_ward_bin();
        const char *argv[] = {ward, "run", main_path, NULL};
        int rc = run_ward(argv, out, sizeof(out), err, sizeof(err));
        ASSERT_EQ_INT(rc, 42);
        ASSERT_STREQ(err, "");
        (void)ward_plat_rm_rf(dir);
    }
}

int main(void) {
    RUN_TEST(test_e2e_trait_non_receiver_self_and_object_safety);
    RUN_TEST(test_e2e_primitive_trait_method_calls);
    RUN_TEST(test_e2e_impl_trait_for_ref_str_and_unit);
    RUN_TEST(test_e2e_comptime_unit_type_arg);
    RUN_TEST(test_e2e_impl_on_concrete_option_and_result);
    RUN_TEST(test_e2e_generic_impl_option_result_and_lifetimes);
    RUN_TEST(test_e2e_generic_impl_cross_module_visibility);
    RUN_TEST(test_e2e_comptime_multi_trait_bounds_and_cross_module);
    RUN_TEST(test_e2e_unsafe_return_in_comptime_if);
    RUN_TEST(test_e2e_wildcard_underscore_immediate_drop_and_borrow_release);
    RUN_TEST(test_e2e_zst_dangling_deref_c11);
    RUN_TEST(test_e2e_comptime_type_call_assoc_fn);
    RUN_TEST(test_e2e_nested_comptime_type_call);
    RUN_TEST(test_e2e_slice_type_in_expression_position);
    RUN_TEST(test_e2e_conditional_trait_impl_on_comptime_struct);
    RUN_TEST(test_e2e_comptime_before_self_dot_call);
    RUN_TEST(test_e2e_raw_ptr_in_comptime_type_arg_and_type_call_struct_lit);
    return TEST_REPORT("stdlib_compat_e2e");
}
