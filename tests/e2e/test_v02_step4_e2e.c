#define _POSIX_C_SOURCE 200809L

#include "test_harness.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef WARD_BIN
#define WARD_BIN "build/san/bin/ward"
#endif

static const char *get_ward_bin(void) {
    const char *env = getenv("WARD_BIN");
    return (env != NULL && env[0] != '\0') ? env : WARD_BIN;
}

static int run_process_capture(const char *const *argv, char *out_buf,
                               size_t out_size, char *err_buf,
                               size_t err_size) {
    if (out_buf != NULL && out_size > 0) {
        out_buf[0] = '\0';
    }
    if (err_buf != NULL && err_size > 0) {
        err_buf[0] = '\0';
    }

    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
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
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }

    close(out_pipe[1]);
    close(err_pipe[1]);

    size_t out_used = 0;
    size_t err_used = 0;
    char chunk[256];

    for (;;) {
        ssize_t n = read(out_pipe[0], chunk, sizeof(chunk));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        if (out_buf != NULL && out_size > 1 && out_used + 1 < out_size) {
            size_t avail = out_size - 1 - out_used;
            size_t copy = (size_t)n < avail ? (size_t)n : avail;
            memcpy(out_buf + out_used, chunk, copy);
            out_used += copy;
            out_buf[out_used] = '\0';
        }
    }
    close(out_pipe[0]);

    for (;;) {
        ssize_t n = read(err_pipe[0], chunk, sizeof(chunk));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        if (err_buf != NULL && err_size > 1 && err_used + 1 < err_size) {
            size_t avail = err_size - 1 - err_used;
            size_t copy = (size_t)n < avail ? (size_t)n : avail;
            memcpy(err_buf + err_used, chunk, copy);
            err_used += copy;
            err_buf[err_used] = '\0';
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

static bool write_text_file(const char *path, const char *content) {
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return false;
    }
    size_t len = strlen(content);
    bool ok = (fwrite(content, 1, len, f) == len);
    if (fclose(f) != 0) {
        ok = false;
    }
    return ok;
}

TEST(test_e2e_v02_step4_unsafe_malloc_ptr_arith_and_raw_slice) {
    char tmpl[] = "/tmp/ward_v02_s4_XXXXXX";
    char *dir = mkdtemp(tmpl);
    ASSERT_NOT_NULL(dir);

    char src_path[256];
    (void)snprintf(src_path, sizeof(src_path), "%s/unsafe_heap.wd", dir);

    const char *src =
        "extern \"C\" fn malloc(size: usize) -> *mut u8;\n"
        "extern \"C\" fn free(ptr: *mut u8);\n"
        "struct HeapBuf {\n"
        "    ptr: *mut i32,\n"
        "    len: usize,\n"
        "}\n"
        "impl HeapBuf {\n"
        "    fn new(n: usize) -> Self {\n"
        "        let raw: *mut u8 = unsafe { malloc(n * 4) };\n"
        "        return Self { ptr: raw as *mut i32, len: n };\n"
        "    }\n"
        "    unsafe fn write(self: &mut Self, idx: usize, val: i32) {\n"
        "        let dst: *mut i32 = self.ptr.add(idx);\n"
        "        *dst = val;\n"
        "    }\n"
        "    fn as_slice(self: &Self) -> &[i32] {\n"
        "        return unsafe { self.ptr.as_slice(self.len) };\n"
        "    }\n"
        "    fn drop(self: &mut Self) {\n"
        "        unsafe { free(self.ptr as *mut u8); }\n"
        "    }\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    var buf = HeapBuf::new(4);\n"
        "    unsafe {\n"
        "        buf.write(0, 5);\n"
        "        buf.write(1, 10);\n"
        "        buf.write(2, 12);\n"
        "        buf.write(3, 15);\n"
        "    }\n"
        "    let last_ref: &i32 = unsafe {\n"
        "        let end: *const i32 = (buf.ptr as *const i32).add(4);\n"
        "        end.sub(1) as &i32\n"
        "    };\n"
        "    var sum: i32 = 0;\n"
        "    for x in buf.as_slice() {\n"
        "        sum = sum + x;\n"
        "    }\n"
        "    if *last_ref == 15 {\n"
        "        return sum;\n" /* 5 + 10 + 12 + 15 = 42 */
        "    }\n"
        "    return 1;\n"
        "}\n";
    ASSERT_TRUE(write_text_file(src_path, src));

    const char *argv[] = {get_ward_bin(), "run", src_path, NULL};
    char out_buf[512];
    char err_buf[2048];
    int rc = run_process_capture(argv, out_buf, sizeof(out_buf), err_buf,
                                 sizeof(err_buf));

    ASSERT_EQ_INT(rc, 42);

    (void)unlink(src_path);
    (void)rmdir(dir);
}

TEST(test_e2e_v02_step4_should_fail_raw_deref_and_ffi_outside_unsafe) {
    char tmpl[] = "/tmp/ward_v02_s4b_XXXXXX";
    char *dir = mkdtemp(tmpl);
    ASSERT_NOT_NULL(dir);

    char src1[256];
    (void)snprintf(src1, sizeof(src1), "%s/bad_deref.wd", dir);
    ASSERT_TRUE(write_text_file(
        src1,
        "fn bad(p: *const i32) -> i32 { return *p; }\n"
        "fn main() -> i32 { return 0; }\n"));
    const char *argv1[] = {get_ward_bin(), "check", src1, NULL};
    char out_buf[512];
    char err_buf[2048];
    int rc1 = run_process_capture(argv1, out_buf, sizeof(out_buf), err_buf,
                                  sizeof(err_buf));
    ASSERT_TRUE(rc1 != 0);
    ASSERT_STR_CONTAINS(err_buf, "E0304");
    ASSERT_STR_CONTAINS(err_buf, "unsafe");

    char src2[256];
    (void)snprintf(src2, sizeof(src2), "%s/bad_ffi.wd", dir);
    ASSERT_TRUE(write_text_file(
        src2,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "fn main() -> i32 { puts(\"hi\"); return 0; }\n"));
    const char *argv2[] = {get_ward_bin(), "check", src2, NULL};
    int rc2 = run_process_capture(argv2, out_buf, sizeof(out_buf), err_buf,
                                  sizeof(err_buf));
    ASSERT_TRUE(rc2 != 0);
    ASSERT_STR_CONTAINS(err_buf, "E0304");
    ASSERT_STR_CONTAINS(err_buf, "unsafe");

    (void)unlink(src1);
    (void)unlink(src2);
    (void)rmdir(dir);
}

TEST(test_e2e_v02_step4_generic_vec_non_copy_ptr_read_write_drop_in_place) {
    char tmpl[] = "/tmp/ward_v02_s4c_XXXXXX";
    char *dir = mkdtemp(tmpl);
    ASSERT_NOT_NULL(dir);

    char src_path[256];
    (void)snprintf(src_path, sizeof(src_path), "%s/vec_non_copy.wd", dir);

    const char *src =
        "extern \"C\" fn malloc(size: usize) -> *mut u8;\n"
        "extern \"C\" fn free(ptr: *mut u8);\n"
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "\n"
        "struct Res {\n"
        "    id: i32,\n"
        "}\n"
        "impl Res {\n"
        "    fn drop(self: &mut Self) {\n"
        "        if self.id == 1 { unsafe { puts(\"drop:1\"); } }\n"
        "        else if self.id == 2 { unsafe { puts(\"drop:2\"); } }\n"
        "        else if self.id == 3 { unsafe { puts(\"drop:3\"); } }\n"
        "        else if self.id == 4 { unsafe { puts(\"drop:4\"); } }\n"
        "        else if self.id == 5 { unsafe { puts(\"drop:5\"); } }\n"
        "    }\n"
        "}\n"
        "\n"
        "fn Vec(comptime T: type) -> type {\n"
        "    return struct {\n"
        "        ptr: *mut T,\n"
        "        len: usize,\n"
        "        cap: usize,\n"
        "\n"
        "        pub fn with_capacity(c: usize) -> Self {\n"
        "            let elem_sz: usize = comptime { T.size() } as usize;\n"
        "            var raw: *mut u8 = (0 as usize) as *mut u8;\n"
        "            if c > 0 && elem_sz > 0 {\n"
        "                raw = unsafe { malloc(c * elem_sz) };\n"
        "            }\n"
        "            return Self { ptr: raw as *mut T, len: 0, cap: c };\n"
        "        }\n"
        "\n"
        "        pub fn push(self: &mut Self, val: T) {\n"
        "            unsafe { self.ptr.add(self.len).write(val); }\n"
        "            self.len = self.len + 1;\n"
        "        }\n"
        "\n"
        "        pub fn pop(self: &mut Self) -> Option<T> {\n"
        "            if self.len == 0 {\n"
        "                return None;\n"
        "            }\n"
        "            self.len = self.len - 1;\n"
        "            let v: T = unsafe { self.ptr.add(self.len).read() };\n"
        "            return Some(v);\n"
        "        }\n"
        "\n"
        "        pub fn drop(self: &mut Self) {\n"
        "            var i: usize = 0;\n"
        "            while i < self.len {\n"
        "                unsafe { self.ptr.add(i).drop_in_place(); }\n"
        "                i = i + 1;\n"
        "            }\n"
        "            let raw: *mut u8 = self.ptr as *mut u8;\n"
        "            if (raw as usize) != 0 {\n"
        "                unsafe { free(raw); }\n"
        "            }\n"
        "        }\n"
        "    };\n"
        "}\n"
        "\n"
        "fn main() -> i32 {\n"
        "    var total: i32 = 0;\n"
        "    {\n"
        "        let VRes = Vec(Res);\n"
        "        var vr: Vec(Res) = VRes::with_capacity(4);\n"
        "        vr.push(Res { id: 1 });\n"
        "        vr.push(Res { id: 2 });\n"
        "        vr.push(Res { id: 3 });\n"
        "        if let Some(popped) = vr.pop() {\n"
        "            total = total + popped.id;\n"
        "        }\n"
        "        // vr drops remaining [1, 2] -> drop:1, drop:2\n"
        "    }\n"
        "    // Also test Copy Vec(i32) and ZST Vec(())\n"
        "    let VInt = Vec(i32);\n"
        "    var vi: Vec(i32) = VInt::with_capacity(4);\n"
        "    vi.push(19);\n"
        "    vi.push(20);\n"
        "    if let Some(a) = vi.pop() { total = total + a; }\n"
        "    if let Some(b) = vi.pop() { total = total + b; }\n"
        "    let VUnit = Vec(());\n"
        "    var vu: Vec(()) = VUnit::with_capacity(2);\n"
        "    vu.push(());\n"
        "    let _u: Option<()> = vu.pop();\n"
        "    // Test drop_in_place on heap Option<Res> (Some(4) and None)\n"
        "    let osz: usize = comptime { Option<Res>.size() } as usize;\n"
        "    let opt_raw: *mut u8 = unsafe { malloc(osz * 2) };\n"
        "    let opt_ptr: *mut Option<Res> = opt_raw as *mut Option<Res>;\n"
        "    unsafe {\n"
        "        opt_ptr.write(Some(Res { id: 4 }));\n"
        "        opt_ptr.add(1).write(None);\n"
        "        opt_ptr.drop_in_place();\n"
        "        opt_ptr.add(1).drop_in_place();\n"
        "        free(opt_raw);\n"
        "    }\n"
        "    // Conditional write drops only when not moved\n"
        "    let r5 = Res { id: 5 };\n"
        "    if false {\n"
        "        let dummy: *mut Res = (0 as usize) as *mut Res;\n"
        "        unsafe { dummy.write(r5); }\n"
        "    }\n"
        "    return total;\n"
        "}\n";

    ASSERT_TRUE(write_text_file(src_path, src));

    const char *argv[] = {get_ward_bin(), "run", src_path, NULL};
    char out_buf[1024];
    char err_buf[2048];
    int rc = run_process_capture(argv, out_buf, sizeof(out_buf), err_buf,
                                 sizeof(err_buf));
    if (rc != 42) {
        fprintf(stderr, "vec_non_copy failed (rc=%d):\nout:%s\nerr:%s\n", rc,
                out_buf, err_buf);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(out_buf,
                 "drop:3\n"
                 "drop:1\n"
                 "drop:2\n"
                 "drop:4\n"
                 "drop:5\n");

    (void)unlink(src_path);
    (void)rmdir(dir);
}

int main(void) {
    RUN_TEST(test_e2e_v02_step4_unsafe_malloc_ptr_arith_and_raw_slice);
    RUN_TEST(test_e2e_v02_step4_should_fail_raw_deref_and_ffi_outside_unsafe);
    RUN_TEST(test_e2e_v02_step4_generic_vec_non_copy_ptr_read_write_drop_in_place);
    return TEST_REPORT("v02_step4_e2e");
}
