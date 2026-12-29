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

static int run_cmd_capture(const char *const *argv, char *out_buf,
                           size_t out_size, char *err_buf, size_t err_size) {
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

        execvp(argv[0], (char *const *)argv);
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

static bool write_file_str(const char *path, const char *content) {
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

/* E2E Test 1: Generic RingBuffer(comptime T: type, comptime CAP: usize) -> type
 * instantiated for both `i32` and a custom droppable `Resource` struct.
 * Verifies:
 *  - comptime assert(CAP > 0, ...) (both passing and failing CAP == 0)
 *  - FIFO push/pop, wrap-around, full Err(1), empty None
 *  - Deterministic drop order on popped Resource, rejected push Resource,
 *    and remaining buffered Resources on scope exit
 *  - Clean compilation & execution under strict C11 + ASan/UBSan */
TEST(test_m4_e2e_generic_ring_buffer) {
    char dir_tmpl[] = "/tmp/ward_m4_rb_XXXXXX";
    char *tmp_dir = mkdtemp(dir_tmpl);
    ASSERT_TRUE(tmp_dir != NULL);

    char wd_path[512];
    char c_path[512];
    char bin_path[512];
    (void)snprintf(wd_path, sizeof(wd_path), "%s/ring_buffer.wd", tmp_dir);
    (void)snprintf(c_path, sizeof(c_path), "%s/ring_buffer.c", tmp_dir);
    (void)snprintf(bin_path, sizeof(bin_path), "%s/ring_buffer_san", tmp_dir);

    const char *src =
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "\n"
        "struct Resource {\n"
        "    id: i32,\n"
        "}\n"
        "\n"
        "impl Resource {\n"
        "    fn drop(self: &mut Self) {\n"
        "        unsafe {\n"
        "            if self.id == 1 {\n"
        "                puts(\"drop 1\");\n"
        "            } else if self.id == 2 {\n"
        "                puts(\"drop 2\");\n"
        "            } else if self.id == 3 {\n"
        "                puts(\"drop 3\");\n"
        "            } else if self.id == 4 {\n"
        "                puts(\"drop 4\");\n"
        "            } else {\n"
        "                puts(\"drop other\");\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n"
        "\n"
        "fn RingBuffer(comptime T: type, comptime CAP: usize) -> type {\n"
        "    comptime assert(CAP > 0, \"RingBuffer capacity must be > 0\");\n"
        "    return struct {\n"
        "        data: [Option<T>; CAP],\n"
        "        head: usize,\n"
        "        tail: usize,\n"
        "        len: usize,\n"
        "\n"
        "        fn new() -> Self {\n"
        "            return Self {\n"
        "                data: [None; CAP],\n"
        "                head: 0,\n"
        "                tail: 0,\n"
        "                len: 0,\n"
        "            };\n"
        "        }\n"
        "\n"
        "        fn push(self: &mut Self, val: T) -> Result<(), i32> {\n"
        "            if self.len == CAP {\n"
        "                return Err(1);\n"
        "            }\n"
        "            self.data[self.tail] = Some(val);\n"
        "            self.tail = (self.tail + 1) % CAP;\n"
        "            self.len = self.len + 1;\n"
        "            return Ok(());\n"
        "        }\n"
        "\n"
        "        fn pop(self: &mut Self) -> Option<T> {\n"
        "            if self.len == 0 {\n"
        "                return None;\n"
        "            }\n"
        "            let item: Option<T> = self.data[self.head].take();\n"
        "            self.head = (self.head + 1) % CAP;\n"
        "            self.len = self.len - 1;\n"
        "            return item;\n"
        "        }\n"
        "    };\n"
        "}\n"
        "\n"
        "fn test_i32_ring() -> i32 {\n"
        "    let IntRing = RingBuffer(i32, 3);\n"
        "    var rb: IntRing = IntRing::new();\n"
        "\n"
        "    if let None = rb.pop() {\n"
        "        unsafe { puts(\"empty ok\"); }\n"
        "    }\n"
        "    if let Ok(_) = rb.push(10) {}\n"
        "    if let Ok(_) = rb.push(20) {}\n"
        "    if let Ok(_) = rb.push(30) {}\n"
        "    if let Err(e) = rb.push(99) {\n"
        "        if e == 1 {\n"
        "            unsafe { puts(\"full ok\"); }\n"
        "        }\n"
        "    }\n"
        "\n"
        "    var sum: i32 = 0;\n"
        "    if let Some(v) = rb.pop() { sum = sum + v; }\n" /* 10 */
        "    if let Ok(_) = rb.push(12) {}\n"                /* wrap around */
        "    if let Some(v) = rb.pop() { sum = sum + v; }\n" /* 20 */
        "    if let Some(v) = rb.pop() { sum = sum + v; }\n" /* 30 */
        "    if let Some(v) = rb.pop() { sum = sum + v; }\n" /* 12 -> total 72 */
        "    return sum;\n"
        "}\n"
        "\n"
        "fn test_resource_ring() {\n"
        "    let ResRing = RingBuffer(Resource, 2);\n"
        "    var rb: ResRing = ResRing::new();\n"
        "    if let Ok(_) = rb.push(Resource { id: 1 }) {}\n"
        "    if let Ok(_) = rb.push(Resource { id: 2 }) {}\n"
        "    if let Err(_) = rb.push(Resource { id: 3 }) {\n"
        "        unsafe { puts(\"res full\"); }\n"
        "    }\n"
        "    {\n"
        "        if let Some(r) = rb.pop() {\n"
        "            if r.id == 1 {\n"
        "                unsafe { puts(\"popped 1\"); }\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "    if let Ok(_) = rb.push(Resource { id: 4 }) {}\n"
        "    unsafe { puts(\"leaving res scope\"); }\n"
        "}\n"
        "\n"
        "fn main() -> i32 {\n"
        "    let s: i32 = test_i32_ring();\n"
        "    test_resource_ring();\n"
        "    unsafe { puts(\"done\"); }\n"
        "    return s - 30;\n" /* 72 - 30 = 42 */
        "}\n";

    ASSERT_TRUE(write_file_str(wd_path, src));

    /* 1. Run via `ward run` */
    const char *run_argv[] = {WARD_BIN, "run", wd_path, NULL};
    char out[4096];
    char err[4096];
    int rc = run_cmd_capture(run_argv, out, sizeof(out), err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "ward run failed (rc=%d)\nstdout:\n%s\nstderr:\n%s\n",
                rc, out, err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(out,
                 "empty ok\n"
                 "full ok\n"
                 "drop 3\n"
                 "res full\n"
                 "popped 1\n"
                 "drop 1\n"
                 "leaving res scope\n"
                 "drop 4\n"
                 "drop 2\n"
                 "done\n");

    /* 2. Emit C and compile under strict C11 + ASan/UBSan */
    const char *emit_argv[] = {WARD_BIN, "build", wd_path, "--emit=c", NULL};
    char c_out[65536];
    int emit_rc =
        run_cmd_capture(emit_argv, c_out, sizeof(c_out), err, sizeof(err));
    ASSERT_EQ_INT(emit_rc, 0);
    ASSERT_TRUE(write_file_str(c_path, c_out));

    const char *cc = getenv("CC");
    if (cc == NULL || cc[0] == '\0') {
        cc = "cc";
    }
    const char *cc_argv[] = {cc,
                             "-std=c11",
                             "-Wall",
                             "-Wextra",
                             "-Werror",
                             "-Wpedantic",
                             "-fsanitize=address,undefined",
                             "-fno-sanitize-recover=all",
                             "-o",
                             bin_path,
                             c_path,
                             NULL};
    int cc_rc = run_cmd_capture(cc_argv, out, sizeof(out), err, sizeof(err));
    if (cc_rc != 0) {
        fprintf(stderr, "strict cc failed:\n%s\n", err);
    }
    ASSERT_EQ_INT(cc_rc, 0);

    const char *exec_argv[] = {bin_path, NULL};
    int san_rc = run_cmd_capture(exec_argv, out, sizeof(out), err, sizeof(err));
    ASSERT_EQ_INT(san_rc, 42);
    ASSERT_STREQ(err, "");

    /* 3. Verify `comptime assert(CAP > 0, ...)` fails with E0501 for CAP == 0 */
    char bad_wd[512];
    (void)snprintf(bad_wd, sizeof(bad_wd), "%s/bad_cap.wd", tmp_dir);
    const char *bad_src =
        "fn RingBuffer(comptime T: type, comptime CAP: usize) -> type {\n"
        "    comptime assert(CAP > 0, \"RingBuffer capacity must be > 0\");\n"
        "    return struct { len: usize };\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let Bad = RingBuffer(i32, 0);\n"
        "    return 0;\n"
        "}\n";
    ASSERT_TRUE(write_file_str(bad_wd, bad_src));
    const char *bad_argv[] = {WARD_BIN, "build", bad_wd, "--emit=c", NULL};
    int bad_rc = run_cmd_capture(bad_argv, out, sizeof(out), err, sizeof(err));
    ASSERT_TRUE(bad_rc != 0);
    ASSERT_STR_CONTAINS(err, "E0501");
    ASSERT_STR_CONTAINS(err, "RingBuffer capacity must be > 0");

    (void)unlink(bad_wd);
    (void)unlink(bin_path);
    (void)unlink(c_path);
    (void)unlink(wd_path);
    (void)rmdir(tmp_dir);
}

/* E2E Test 2: Comptime Reflection & Dead-Branch Pruning via `ward run`. */
TEST(test_m4_e2e_comptime_reflection_and_dead_branch_pruning) {
    char dir_tmpl[] = "/tmp/ward_m4_refl_XXXXXX";
    char *tmp_dir = mkdtemp(dir_tmpl);
    ASSERT_TRUE(tmp_dir != NULL);

    char wd_path[512];
    (void)snprintf(wd_path, sizeof(wd_path), "%s/reflection.wd", tmp_dir);

    const char *src =
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "\n"
        "fn inspect_and_extract(comptime T: type, val: T, fallback: i32) -> i32 {\n"
        "    unsafe { puts(T.name()); }\n"
        "    comptime if T.is_option() {\n"
        "        comptime assert(T.unwrap_type() == i32, \"expected Option<i32>\");\n"
        "        return match val {\n"
        "            Some(x) => x,\n"
        "            None => fallback,\n"
        "        };\n"
        "    } else {\n"
        "        comptime assert(T.is_c_abi(), \"expected C-ABI scalar\");\n"
        "        return val + T.size();\n"
        "    }\n"
        "}\n"
        "\n"
        "fn main() -> i32 {\n"
        "    let a: i32 = inspect_and_extract(Option<i32>, Some(20), 0);\n"
        "    let b: i32 = inspect_and_extract(Option<i32>, None, 10);\n"
        "    let c: i32 = inspect_and_extract(i32, 8, 99);\n" /* 8 + 4 = 12 */
        "    return a + b + c;\n"                            /* 20 + 10 + 12 = 42 */
        "}\n";

    ASSERT_TRUE(write_file_str(wd_path, src));

    const char *run_argv[] = {WARD_BIN, "run", wd_path, NULL};
    char out[4096];
    char err[4096];
    int rc = run_cmd_capture(run_argv, out, sizeof(out), err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "ward run failed (rc=%d)\nstdout:\n%s\nstderr:\n%s\n",
                rc, out, err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(out,
                 "Option<i32>\n"
                 "Option<i32>\n"
                 "i32\n");

    (void)unlink(wd_path);
    (void)rmdir(tmp_dir);
}

int main(void) {
    RUN_TEST(test_m4_e2e_generic_ring_buffer);
    RUN_TEST(test_m4_e2e_comptime_reflection_and_dead_branch_pruning);
    return TEST_REPORT("m4_e2e");
}
