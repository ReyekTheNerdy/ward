#define _POSIX_C_SOURCE 200809L

#include "test_harness.h"
#include "ward/platform.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef WARD_BIN
#define WARD_BIN "./build/san/bin/ward"
#endif

static int run_cmd_in_dir(const char *cwd, const char *cc_flags,
                          const char *const *argv, char *out_buf,
                          size_t out_size, char *err_buf, size_t err_size) {
    if (out_buf != NULL && out_size > 0) {
        out_buf[0] = '\0';
    }
    if (err_buf != NULL && err_size > 0) {
        err_buf[0] = '\0';
    }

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
        if (cwd != NULL && chdir(cwd) != 0) {
            _exit(126);
        }
        if (cc_flags != NULL) {
            (void)setenv("WARD_CC_FLAGS", cc_flags, 1);
        }
        (void)dup2(out_pipe[1], STDOUT_FILENO);
        (void)dup2(err_pipe[1], STDERR_FILENO);
        close(out_pipe[0]);
        close(out_pipe[1]);
        close(err_pipe[0]);
        close(err_pipe[1]);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }

    close(out_pipe[1]);
    close(err_pipe[1]);

    if (out_buf != NULL && out_size > 0) {
        size_t used = 0;
        for (;;) {
            char tmp[256];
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
        for (;;) {
            char tmp[256];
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

static bool write_text(const char *path, const char *content) {
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return false;
    }
    size_t len = strlen(content);
    bool ok = (len == 0 || fwrite(content, 1, len, f) == len);
    if (fclose(f) != 0) {
        ok = false;
    }
    return ok;
}

static void get_abs_ward(char *buf, size_t size) {
    char resolved[PATH_MAX];
    if (ward_plat_realpath(WARD_BIN, resolved, sizeof(resolved))) {
        (void)snprintf(buf, size, "%s", resolved);
    } else {
        (void)snprintf(buf, size, "%s", WARD_BIN);
    }
}

/* v0.2.0 Exit Criteria: Self-Hosting Readiness Mini-Scroll Fixture
 *
 * Workspace layout:
 *   scroll.toml
 *   src/arena.wd  — Bump Arena using unsafe, extern "C" malloc/free,
 *                   bitwise alignment math, and deterministic fn drop.
 *   src/vec.wd    — Generic Vec(comptime T: type) -> type with dynamic
 *                   growth, push, as_slice() -> &[T], as_mut_slice() -> &mut [T],
 *                   and deterministic fn drop.
 *   src/main.wd   — Imports both via mod/use, allocates structs in Arena and
 *                   Vec, iterates with `for`, verifies zero leaks & zero UB
 *                   under ASan/UBSan + strict `-Wall -Wextra -Werror -Wpedantic`. */
TEST(test_v02_step6_self_host_mini_scroll_fixture) {
    char ward_bin[PATH_MAX];
    get_abs_ward(ward_bin, sizeof(ward_bin));

    char dir_tmpl[] = "/tmp/ward_v02_selfhost_XXXXXX";
    char *proj_dir = mkdtemp(dir_tmpl);
    ASSERT_TRUE(proj_dir != NULL);

    char src_dir[544];
    (void)snprintf(src_dir, sizeof(src_dir), "%s/src", proj_dir);
    ASSERT_EQ_INT(mkdir(src_dir, 0755), 0);

    char p[640];

    /* 1. scroll.toml */
    (void)snprintf(p, sizeof(p), "%s/scroll.toml", proj_dir);
    ASSERT_TRUE(write_text(
        p,
        "[scroll]\n"
        "name = \"mini_selfhost\"\n"
        "version = \"0.2.0\"\n"));

    /* 2. src/arena.wd */
    (void)snprintf(p, sizeof(p), "%s/arena.wd", src_dir);
    ASSERT_TRUE(write_text(
        p,
        "extern \"C\" fn malloc(size: usize) -> *mut u8;\n"
        "extern \"C\" fn free(ptr: *mut u8);\n"
        "\n"
        "pub const DEFAULT_ALIGN: usize = 8;\n"
        "\n"
        "pub struct Arena {\n"
        "    buf: *mut u8,\n"
        "    cap: usize,\n"
        "    pos: usize,\n"
        "}\n"
        "\n"
        "impl Arena {\n"
        "    pub fn new(cap: usize) -> Arena {\n"
        "        let raw: *mut u8 = unsafe { malloc(cap) };\n"
        "        return Arena { buf: raw, cap: cap, pos: 0 };\n"
        "    }\n"
        "\n"
        "    pub fn alloc_raw(&mut self, size: usize, align: usize) -> Option<*mut u8> {\n"
        "        let mask: usize = align - 1;\n"
        "        let aligned: usize = (self.pos + mask) & ~mask;\n"
        "        if aligned + size > self.cap {\n"
        "            return None;\n"
        "        }\n"
        "        let ptr: *mut u8 = unsafe { self.buf.add(aligned) };\n"
        "        self.pos = aligned + size;\n"
        "        return Some(ptr);\n"
        "    }\n"
        "\n"
        "    pub fn used(&self) -> usize {\n"
        "        return self.pos;\n"
        "    }\n"
        "\n"
        "    pub fn remaining(&self) -> usize {\n"
        "        return self.cap - self.pos;\n"
        "    }\n"
        "\n"
        "    fn drop(&mut self) {\n"
        "        if (self.buf as usize) != 0 {\n"
        "            unsafe { free(self.buf); }\n"
        "            self.buf = (0 as usize) as *mut u8;\n"
        "            self.cap = 0;\n"
        "            self.pos = 0;\n"
        "        }\n"
        "    }\n"
        "}\n"));

    /* 3. src/vec.wd */
    (void)snprintf(p, sizeof(p), "%s/vec.wd", src_dir);
    ASSERT_TRUE(write_text(
        p,
        "extern \"C\" fn malloc(size: usize) -> *mut u8;\n"
        "extern \"C\" fn realloc(ptr: *mut u8, size: usize) -> *mut u8;\n"
        "extern \"C\" fn free(ptr: *mut u8);\n"
        "\n"
        "pub fn Vec(comptime T: type) -> type {\n"
        "    comptime assert(T.size() > 0, \"Vec requires non-ZST element type\");\n"
        "    return struct {\n"
        "        ptr: *mut T,\n"
        "        len: usize,\n"
        "        cap: usize,\n"
        "\n"
        "        pub fn new() -> Self {\n"
        "            return Self {\n"
        "                ptr: (0 as usize) as *mut T,\n"
        "                len: 0,\n"
        "                cap: 0,\n"
        "            };\n"
        "        }\n"
        "\n"
        "        pub fn push(&mut self, val: T) {\n"
        "            if self.len == self.cap {\n"
        "                var new_cap: usize = self.cap * 2;\n"
        "                if new_cap == 0 {\n"
        "                    new_cap = 4;\n"
        "                }\n"
        "                let elem_sz: usize = comptime { T.size() } as usize;\n"
        "                let bytes: usize = new_cap * elem_sz;\n"
        "                var new_raw: *mut u8 = (0 as usize) as *mut u8;\n"
        "                if (self.ptr as usize) == 0 {\n"
        "                    new_raw = unsafe { malloc(bytes) };\n"
        "                } else {\n"
        "                    new_raw = unsafe { realloc(self.ptr as *mut u8, bytes) };\n"
        "                }\n"
        "                self.ptr = new_raw as *mut T;\n"
        "                self.cap = new_cap;\n"
        "            }\n"
        "            unsafe {\n"
        "                let slot: *mut T = self.ptr.add(self.len);\n"
        "                *slot = val;\n"
        "            }\n"
        "            self.len = self.len + 1;\n"
        "        }\n"
        "\n"
        "        pub fn len(&self) -> usize {\n"
        "            return self.len;\n"
        "        }\n"
        "\n"
        "        pub fn as_slice(&self) -> &[T] {\n"
        "            return unsafe { self.ptr.as_slice(self.len) };\n"
        "        }\n"
        "\n"
        "        pub fn as_mut_slice(&mut self) -> &mut [T] {\n"
        "            return unsafe { self.ptr.as_mut_slice(self.len) };\n"
        "        }\n"
        "\n"
        "        fn drop(&mut self) {\n"
        "            if (self.ptr as usize) != 0 {\n"
        "                unsafe { free(self.ptr as *mut u8); }\n"
        "                self.ptr = (0 as usize) as *mut T;\n"
        "                self.len = 0;\n"
        "                self.cap = 0;\n"
        "            }\n"
        "        }\n"
        "    };\n"
        "}\n"));

    /* 4. src/main.wd */
    (void)snprintf(p, sizeof(p), "%s/main.wd", src_dir);
    ASSERT_TRUE(write_text(
        p,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "\n"
        "mod arena;\n"
        "mod vec;\n"
        "\n"
        "use arena::{Arena, DEFAULT_ALIGN};\n"
        "use vec::Vec;\n"
        "\n"
        "struct Node {\n"
        "    kind: i32,\n"
        "    val: i32,\n"
        "}\n"
        "\n"
        "fn main() -> i32 {\n"
        "    // 1. Test Arena bump allocation + bitwise alignment math + OOM None\n"
        "    var a: Arena = Arena::new(128);\n"
        "    // Bump 3 unaligned bytes first, then allocate an 8-byte aligned Node\n"
        "    if let Some(raw_hdr) = a.alloc_raw(3, 1) {\n"
        "        unsafe {\n"
        "            *raw_hdr = 7 as u8;\n"
        "            *raw_hdr.add(1) = 8 as u8;\n"
        "            *raw_hdr.add(2) = 9 as u8;\n"
        "        }\n"
        "    } else {\n"
        "        return 1;\n"
        "    }\n"
        "    let node_sz: usize = comptime { Node.size() } as usize;\n"
        "    var arena_val: i32 = 0;\n"
        "    if let Some(raw_node) = a.alloc_raw(node_sz, DEFAULT_ALIGN) {\n"
        "        // Verify alignment: (raw_node as usize) & (DEFAULT_ALIGN - 1) == 0\n"
        "        if ((raw_node as usize) & (DEFAULT_ALIGN - 1)) != 0 {\n"
        "            return 2;\n"
        "        }\n"
        "        // Verify pos was aligned up from 3 -> 8, then + node_sz (8) = 16\n"
        "        if a.used() != 8 + node_sz {\n"
        "            return 3;\n"
        "        }\n"
        "        unsafe {\n"
        "            let np: *mut Node = raw_node as *mut Node;\n"
        "            *np = Node { kind: 1, val: 12 };\n"
        "            arena_val = (*np).val;\n"
        "        }\n"
        "    } else {\n"
        "        return 4;\n"
        "    }\n"
        "    // Request larger than remaining capacity must cleanly return None\n"
        "    if let Some(_) = a.alloc_raw(256, DEFAULT_ALIGN) {\n"
        "        return 5;\n"
        "    }\n"
        "    unsafe { puts(\"arena:ok\"); }\n"
        "\n"
        "    // 2. Test generic Vec(Node) with dynamic growth (>4 items triggers realloc)\n"
        "    let NodeVec = Vec(Node);\n"
        "    var nodes: Vec(Node) = NodeVec::new();\n"
        "    for i in 0..6 {\n"
        "        nodes.push(Node { kind: i % 2, val: i + 1 });\n"
        "    }\n"
        "    // Mutate via as_mut_slice: bump nodes[0].val from 1 -> 10\n"
        "    {\n"
        "        let ms: &mut [Node] = nodes.as_mut_slice();\n"
        "        ms[0].val = 10;\n"
        "    }\n"
        "    // Iterate via `for n in nodes.as_slice()` (val sum = 10+2+3+4+5+6 = 30)\n"
        "    var node_sum: i32 = 0;\n"
        "    for n in nodes.as_slice() {\n"
        "        node_sum = node_sum + n.val;\n"
        "    }\n"
        "    if node_sum != 30 {\n"
        "        return 6;\n"
        "    }\n"
        "    unsafe { puts(\"vec_node:ok\"); }\n"
        "\n"
        "    // 3. Test second specialization Vec(i32) + sub-slicing + for loop\n"
        "    let IntVec = Vec(i32);\n"
        "    var nums: Vec(i32) = IntVec::new();\n"
        "    for i in 1..6 {\n"
        "        nums.push(i * 10);\n"
        "    }\n"
        "    let mid: &[i32] = nums.as_slice()[1..4]; // [20, 30, 40]\n"
        "    var mid_sum: i32 = 0;\n"
        "    for x in mid {\n"
        "        mid_sum = mid_sum + x;\n"
        "    }\n"
        "    if mid_sum != 90 {\n"
        "        return 7;\n"
        "    }\n"
        "    unsafe { puts(\"vec_i32:ok\"); }\n"
        "\n"
        "    // Return 12 + 30 = 42; Arena, nodes, and nums all drop cleanly here.\n"
        "    return arena_val + node_sum;\n"
        "}\n"));

    const char *san_flags =
        "-fsanitize=address,undefined -fno-sanitize-recover=all "
        "-Wall -Wextra -Werror -Wpedantic";

    char out[4096];
    char err[4096];

    /* ward check */
    const char *chk_argv[] = {ward_bin, "check", NULL};
    int rc = run_cmd_in_dir(proj_dir, san_flags, chk_argv, out, sizeof(out),
                            err, sizeof(err));
    if (rc != 0) {
        fprintf(stderr, "ward check failed (rc=%d):\n%s\n", rc, err);
    }
    ASSERT_EQ_INT(rc, 0);

    /* ward build (compiles generated C11 with ASan/UBSan + -Wall -Wextra -Werror -Wpedantic) */
    const char *bld_argv[] = {ward_bin, "build", NULL};
    rc = run_cmd_in_dir(proj_dir, san_flags, bld_argv, out, sizeof(out), err,
                        sizeof(err));
    if (rc != 0) {
        fprintf(stderr, "ward build failed (rc=%d):\n%s\n", rc, err);
    }
    ASSERT_EQ_INT(rc, 0);

    /* ward run (executes sanitized binary -> verifies zero ASan/LSan/UBSan errors) */
    const char *run_argv[] = {ward_bin, "run", NULL};
    rc = run_cmd_in_dir(proj_dir, san_flags, run_argv, out, sizeof(out), err,
                        sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "ward run failed (rc=%d)\nout:\n%s\nerr:\n%s\n", rc,
                out, err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(out, "arena:ok\nvec_node:ok\nvec_i32:ok\n");

    /* ward clean */
    const char *cln_argv[] = {ward_bin, "clean", NULL};
    rc = run_cmd_in_dir(proj_dir, NULL, cln_argv, out, sizeof(out), err,
                        sizeof(err));
    ASSERT_EQ_INT(rc, 0);

    /* Cleanup temp directory */
    char rm_p[640];
    (void)snprintf(rm_p, sizeof(rm_p), "%s/arena.wd", src_dir);
    (void)unlink(rm_p);
    (void)snprintf(rm_p, sizeof(rm_p), "%s/vec.wd", src_dir);
    (void)unlink(rm_p);
    (void)snprintf(rm_p, sizeof(rm_p), "%s/main.wd", src_dir);
    (void)unlink(rm_p);
    (void)rmdir(src_dir);
    (void)snprintf(rm_p, sizeof(rm_p), "%s/scroll.toml", proj_dir);
    (void)unlink(rm_p);
    (void)rmdir(proj_dir);
}

TEST(test_v02_stdlib_generic_impl_trait_and_lifetime_scroll_e2e) {
    char ward_bin[PATH_MAX];
    get_abs_ward(ward_bin, sizeof(ward_bin));

    char dir_tmpl[] = "/tmp/ward_v02_stdlib_XXXXXX";
    char *proj_dir = mkdtemp(dir_tmpl);
    ASSERT_TRUE(proj_dir != NULL);

    char src_dir[544];
    (void)snprintf(src_dir, sizeof(src_dir), "%s/src", proj_dir);
    ASSERT_EQ_INT(mkdir(src_dir, 0755), 0);

    char p[640];
    (void)snprintf(p, sizeof(p), "%s/scroll.toml", proj_dir);
    ASSERT_TRUE(write_text(
        p,
        "[scroll]\n"
        "name = \"stdlib_generics\"\n"
        "version = \"0.2.0\"\n"));

    (void)snprintf(p, sizeof(p), "%s/lib.wd", src_dir);
    ASSERT_TRUE(write_text(
        p,
        "extern \"C\" fn malloc(size: usize) -> *mut u8;\n"
        "extern \"C\" fn free(ptr: *mut u8);\n"
        "\n"
        "pub trait Summable {\n"
        "    fn sum_all(self: &mut Self) -> i32;\n"
        "}\n"
        "\n"
        "pub struct BumpArena {\n"
        "    buf: *mut u8,\n"
        "    cap: usize,\n"
        "    pos: usize,\n"
        "}\n"
        "\n"
        "impl BumpArena {\n"
        "    pub fn new(cap: usize) -> Self {\n"
        "        let raw: *mut u8 = unsafe { malloc(cap) };\n"
        "        return Self { buf: raw, cap: cap, pos: 0 };\n"
        "    }\n"
        "\n"
        "    fn alloc_raw(&mut self, sz: usize, align: usize) -> *mut u8 {\n"
        "        let mask: usize = align - 1;\n"
        "        let aligned: usize = (self.pos + mask) & ~mask;\n"
        "        let ptr: *mut u8 = unsafe { self.buf.add(aligned) };\n"
        "        self.pos = aligned + sz;\n"
        "        return ptr;\n"
        "    }\n"
        "\n"
        "    pub fn alloc(&mut self, comptime T: type, val: T) -> *mut T {\n"
        "        let sz: usize = comptime { T.size() } as usize;\n"
        "        let al: usize = comptime { T.align() } as usize;\n"
        "        let raw: *mut u8 = self.alloc_raw(sz, al);\n"
        "        let typed: *mut T = raw as *mut T;\n"
        "        unsafe { typed.write(val); }\n"
        "        return typed;\n"
        "    }\n"
        "\n"
        "    fn drop(&mut self) {\n"
        "        if (self.buf as usize) != 0 {\n"
        "            unsafe { free(self.buf); }\n"
        "            self.buf = (0 as usize) as *mut u8;\n"
        "        }\n"
        "    }\n"
        "}\n"
        "\n"
        "pub fn SliceIter(comptime T: type) -> type {\n"
        "    return struct<'a> {\n"
        "        slice: &'a [T],\n"
        "        idx: usize,\n"
        "\n"
        "        pub fn new(s: &'a [T]) -> Self {\n"
        "            return Self { slice: s, idx: 0 };\n"
        "        }\n"
        "\n"
        "        pub fn next(&mut self) -> Option<&'a T> {\n"
        "            if self.idx >= self.slice.len() {\n"
        "                return Option::None;\n"
        "            }\n"
        "            let elem: &'a T = &self.slice[self.idx];\n"
        "            self.idx = self.idx + 1;\n"
        "            return Option::Some(elem);\n"
        "        }\n"
        "\n"
        "        impl Summable {\n"
        "            fn sum_all(self: &mut Self) -> i32 {\n"
        "                var acc: i32 = 0;\n"
        "                while true {\n"
        "                    if let Some(v) = self.next() {\n"
        "                        acc = acc + (*v as i32);\n"
        "                    } else {\n"
        "                        break;\n"
        "                    }\n"
        "                }\n"
        "                return acc;\n"
        "            }\n"
        "        }\n"
        "    };\n"
        "}\n"));

    (void)snprintf(p, sizeof(p), "%s/main.wd", src_dir);
    ASSERT_TRUE(write_text(
        p,
        "mod lib;\n"
        "use lib::{BumpArena, SliceIter, Summable};\n"
        "\n"
        "struct Pair { a: i32, b: i32 }\n"
        "\n"
        "fn sum_dyn(s: &mut dyn Summable) -> i32 {\n"
        "    return s.sum_all();\n"
        "}\n"
        "\n"
        "fn make_iter<'a>(s: &'a [i32]) -> SliceIter(i32)<'a> {\n"
        "    let It = SliceIter(i32);\n"
        "    return It::new(s);\n"
        "}\n"
        "\n"
        "fn main() -> i32 {\n"
        "    var arena = BumpArena::new(128);\n"
        "    let p: *mut Pair = arena.alloc(Pair, Pair { a: 7, b: 8 });\n"
        "    let n: *mut i32 = arena.alloc(i32, 5);\n"
        "    let arena_sum: i32 = unsafe {\n"
        "        let pv: Pair = p.read();\n"
        "        let nv: i32 = n.read();\n"
        "        pv.a + pv.b + nv\n" /* 7+8+5 = 20 */
        "    };\n"
        "    var nums: [i32; 3] = [0; 3];\n"
        "    nums[0] = 4;\n"
        "    nums[1] = 6;\n"
        "    nums[2] = 7;\n"
        "    var it = make_iter(&nums[..]);\n"
        "    let iter_sum: i32 = sum_dyn(&mut it);\n" /* 17 */
        "    var bytes: [u8; 2] = [0; 2];\n"
        "    bytes[0] = 2;\n"
        "    bytes[1] = 3;\n"
        "    let ByteIt = SliceIter(u8);\n"
        "    var bit = ByteIt::new(&bytes[..]);\n"
        "    let byte_sum: i32 = sum_dyn(&mut bit);\n" /* 5 */
        "    return arena_sum + iter_sum + byte_sum;\n" /* 20+17+5 = 42 */
        "}\n"));

    const char *san_flags =
        "-fsanitize=address,undefined -fno-sanitize-recover=all "
        "-Wall -Wextra -Werror -Wpedantic";

    char out[4096];
    char err[4096];
    const char *run_argv[] = {ward_bin, "run", NULL};
    int rc = run_cmd_in_dir(proj_dir, san_flags, run_argv, out, sizeof(out),
                            err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "stdlib generics e2e failed (rc=%d)\nout:\n%s\nerr:\n%s\n",
                rc, out, err);
    }
    ASSERT_EQ_INT(rc, 42);

    const char *cln_argv[] = {ward_bin, "clean", NULL};
    rc = run_cmd_in_dir(proj_dir, NULL, cln_argv, out, sizeof(out), err,
                        sizeof(err));
    ASSERT_EQ_INT(rc, 0);

    char rm_p[640];
    (void)snprintf(rm_p, sizeof(rm_p), "%s/lib.wd", src_dir);
    (void)unlink(rm_p);
    (void)snprintf(rm_p, sizeof(rm_p), "%s/main.wd", src_dir);
    (void)unlink(rm_p);
    (void)rmdir(src_dir);
    (void)snprintf(rm_p, sizeof(rm_p), "%s/scroll.toml", proj_dir);
    (void)unlink(rm_p);
    (void)rmdir(proj_dir);
}

int main(void) {
    RUN_TEST(test_v02_step6_self_host_mini_scroll_fixture);
    RUN_TEST(test_v02_stdlib_generic_impl_trait_and_lifetime_scroll_e2e);
    return TEST_REPORT("v02_step6_e2e");
}
