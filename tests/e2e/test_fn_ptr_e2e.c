#define _POSIX_C_SOURCE 200809L

#include "test_harness.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

static bool write_text(const char *path, const char *content) {
    FILE *f = fopen(path, "w");
    if (f == NULL) {
        return false;
    }
    fputs(content, f);
    return fclose(f) == 0;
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

TEST(test_e2e_fn_ptr_c_qsort_callback) {
    char dir_tmpl[] = "/tmp/ward_e2e_qsort_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/qsort_demo.wd", dir);

    ASSERT_TRUE(write_text(
        wd_path,
        "extern \"C\" fn qsort(\n"
        "    base: *mut u8,\n"
        "    nmemb: usize,\n"
        "    size: usize,\n"
        "    cmp: extern \"C\" fn(*const u8, *const u8) -> i32\n"
        ");\n"
        "\n"
        "fn cmp_i32_asc(a: *const u8, b: *const u8) -> i32 {\n"
        "    let va: i32 = unsafe { *(a as *const i32) };\n"
        "    let vb: i32 = unsafe { *(b as *const i32) };\n"
        "    if va < vb { return -1; }\n"
        "    if va > vb { return 1; }\n"
        "    return 0;\n"
        "}\n"
        "\n"
        "fn main() -> i32 {\n"
        "    var arr: [i32; 5] = [0; 5];\n"
        "    arr[0] = 30;\n"
        "    arr[1] = 5;\n"
        "    arr[2] = 42;\n"
        "    arr[3] = 1;\n"
        "    arr[4] = 12;\n"
        "    unsafe {\n"
        "        qsort(arr.as_mut_ptr() as *mut u8, 5, comptime { i32.size() }, cmp_i32_asc);\n"
        "    }\n"
        "    if arr[0] == 1 && arr[1] == 5 && arr[2] == 12 && arr[3] == 30 && arr[4] == 42 {\n"
        "        return arr[4];\n"
        "    }\n"
        "    return 1;\n"
        "}\n"));

    char out[512];
    char err[1024];
    const char *run_argv[] = {get_ward_bin(), "run", wd_path, NULL};
    int rc = run_process_capture(run_argv, out, sizeof(out), err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "qsort callback failed (rc=%d):\nout:%s\nerr:%s\n", rc,
                out, err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(err, "");

    unlink(wd_path);
    rmdir(dir);
}

TEST(test_e2e_fn_ptr_vtable_allocator_sort_by_and_hooks) {
    char dir_tmpl[] = "/tmp/ward_e2e_fnptr_vt_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/vtable_alloc.wd", dir);

    ASSERT_TRUE(write_text(
        wd_path,
        "struct AllocTable {\n"
        "    alloc: fn(usize) -> *mut u8,\n"
        "    used: fn() -> usize\n"
        "}\n"
        "\n"
        "static mut ARENA: [u8; 64] = [0; 64];\n"
        "static mut POS: usize = 0;\n"
        "static mut HOOK: Option<fn(i32) -> i32> = None;\n"
        "\n"
        "fn bump_alloc(n: usize) -> *mut u8 {\n"
        "    unsafe {\n"
        "        let off: usize = POS;\n"
        "        POS = POS + n;\n"
        "        return (&mut ARENA[off]) as *mut u8;\n"
        "    }\n"
        "}\n"
        "\n"
        "fn bump_used() -> usize {\n"
        "    return unsafe { POS };\n"
        "}\n"
        "\n"
        "fn sort_by(s: &mut [i32], cmp: fn(i32, i32) -> i32) {\n"
        "    let n: usize = s.len();\n"
        "    var i: usize = 0;\n"
        "    while i < n {\n"
        "        var j: usize = i + 1;\n"
        "        while j < n {\n"
        "            if cmp(s[j], s[i]) < 0 {\n"
        "                let tmp: i32 = s[i];\n"
        "                s[i] = s[j];\n"
        "                s[j] = tmp;\n"
        "            }\n"
        "            j = j + 1;\n"
        "        }\n"
        "        i = i + 1;\n"
        "    }\n"
        "}\n"
        "\n"
        "fn desc_cmp(a: i32, b: i32) -> i32 { return b - a; }\n"
        "fn add_ten(x: i32) -> i32 { return x + 10; }\n"
        "fn pick_fn(use_add: bool) -> fn(i32) -> i32 {\n"
        "    if use_add { return add_ten; }\n"
        "    return add_ten;\n"
        "}\n"
        "\n"
        "fn main() -> i32 {\n"
        "    comptime assert((fn(i32) -> i32).is_c_abi(), \"fn ptr is C ABI\");\n"
        "    comptime assert((fn(i32) -> i32).is_copy(), \"fn ptr is Copy\");\n"
        "    comptime assert(!(fn(i32) -> i32).needs_drop(), \"fn ptr no drop\");\n"
        "    comptime assert(Option<fn(i32) -> i32>.size() == (fn(i32) -> i32).size(), \"Option<fn> NPO\");\n"
        "\n"
        "    let vt: AllocTable = AllocTable { alloc: bump_alloc, used: bump_used };\n"
        "    let p: *mut u8 = vt.alloc(8);\n"
        "    unsafe { p.write(12); }\n"
        "\n"
        "    var nums: [i32; 3] = [0; 3];\n"
        "    nums[0] = 3;\n"
        "    nums[1] = 20;\n"
        "    nums[2] = 7;\n"
        "    sort_by(&mut nums, desc_cmp);\n"
        "\n"
        "    unsafe { HOOK = Some(pick_fn(true)); }\n"
        "    let hval: i32 = unsafe {\n"
        "        match HOOK {\n"
        "            Some(cb) => cb(0),\n"
        "            None => 0,\n"
        "        }\n"
        "    };\n"
        "\n"
        "    let used_ok: bool = vt.used() == 8;\n"
        "    if used_ok && nums[0] == 20 && nums[1] == 7 && nums[2] == 3 {\n"
        "        return unsafe { (p.read() as i32) } + nums[0] + hval;\n"
        "    }\n"
        "    return 1;\n"
        "}\n"));

    char out[512];
    char err[1024];
    const char *run_argv[] = {get_ward_bin(), "run", wd_path, NULL};
    int rc = run_process_capture(run_argv, out, sizeof(out), err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "vtable/sort_by failed (rc=%d):\nout:%s\nerr:%s\n", rc,
                out, err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(err, "");

    unlink(wd_path);
    rmdir(dir);
}

int main(void) {
    RUN_TEST(test_e2e_fn_ptr_c_qsort_callback);
    RUN_TEST(test_e2e_fn_ptr_vtable_allocator_sort_by_and_hooks);
    return TEST_REPORT("fn_ptr_e2e");
}
