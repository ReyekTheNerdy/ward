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
    if (waitpid(pid, &status, 0) < 0) {
        return -1;
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    return -1;
}

TEST(test_e2e_lookup_tables_inline_index_for_and_dyn_array) {
    char dir_tmpl[] = "/tmp/ward_e2e_arrlut_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/main.wd", dir);

    const char *src =
        "static HEX_DIGITS: [u8; 16] = [\n"
        "    b'0', b'1', b'2', b'3', b'4', b'5', b'6', b'7',\n"
        "    b'8', b'9', b'a', b'b', b'c', b'd', b'e', b'f',\n"
        "];\n"
        "const UTF8_WIDTH_HI: [u8; 4] = [1, 2, 3, 4];\n"
        "trait Val { fn get(self: &Self) -> i32; }\n"
        "struct A { x: i32 }\n"
        "struct B { y: i32 }\n"
        "impl Val for A { fn get(self: &Self) -> i32 { return self.x; } }\n"
        "impl Val for B { fn get(self: &Self) -> i32 { return self.y * 2; } }\n"
        "fn main() -> i32 {\n"
        "    let a = A { x: 5 };\n"
        "    let b = B { y: 6 };\n"
        "    let items: [&dyn Val; 2] = [&a, &b];\n"
        "    var total: i32 = 0;\n"
        "    for i in 0..2 as usize {\n"
        "        total = total + items[i].get();\n"
        "    }\n"
        "    // total = 5 + 12 = 17\n"
        "    for n in [1, 2, 3, 4] {\n"
        "        total = total + n;\n"
        "    }\n"
        "    // total = 27\n"
        "    let grid: [[i32; 2]; 2] = [[1, 2], [3, 4]];\n"
        "    let inline_v: i32 = [10, 20, 30][1];\n"
        "    let hex_ok: bool = HEX_DIGITS[15] == b'f' && HEX_DIGITS[0] == b'0';\n"
        "    let w: i32 = UTF8_WIDTH_HI[2] as i32;\n"
        "    if !hex_ok {\n"
        "        return 1;\n"
        "    }\n"
        "    // 27 + 4 + 20 + 3 = 54\n"
        "    return total + grid[1][1] + inline_v + w;\n"
        "}\n";
    ASSERT_TRUE(write_text(wd_path, src));

    char out[256];
    char err[2048];
    const char *argv[] = {get_ward_bin(), "run", wd_path, NULL};
    int rc = run_process_capture(argv, out, sizeof(out), err, sizeof(err));
    if (rc != 54) {
        fprintf(stderr, "ward run failed (rc=%d):\nstdout: %s\nstderr: %s\n",
                rc, out, err);
    }
    ASSERT_EQ_INT(rc, 54);

    unlink(wd_path);
    rmdir(dir);
}

TEST(test_e2e_owned_droppable_array_literal_no_double_drop) {
    char dir_tmpl[] = "/tmp/ward_e2e_arrdrop_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/main.wd", dir);

    const char *src =
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "struct Res { tag: *const u8 }\n"
        "impl Res {\n"
        "    fn drop(self: &mut Self) {\n"
        "        unsafe { puts(self.tag); }\n"
        "    }\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let r1 = Res { tag: \"drop1\" };\n"
        "    let r2 = Res { tag: \"drop2\" };\n"
        "    let _arr: [Res; 3] = [r1, r2, Res { tag: \"drop3\" }];\n"
        "    return 0;\n"
        "}\n";
    ASSERT_TRUE(write_text(wd_path, src));

    char out[512];
    char err[2048];
    const char *argv[] = {get_ward_bin(), "run", wd_path, NULL};
    int rc = run_process_capture(argv, out, sizeof(out), err, sizeof(err));
    if (rc != 0) {
        fprintf(stderr, "ward run failed (rc=%d):\nstdout: %s\nstderr: %s\n",
                rc, out, err);
    }
    ASSERT_EQ_INT(rc, 0);
    ASSERT_STREQ(out, "drop1\ndrop2\ndrop3\n");

    unlink(wd_path);
    rmdir(dir);
}

TEST(test_e2e_should_fail_array_literal_errors) {
    char dir_tmpl[] = "/tmp/ward_e2e_arrbad_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/bad.wd", dir);

    char out[256];
    char err[2048];
    const char *argv[] = {get_ward_bin(), "check", wd_path, NULL};

    /* 1. Mismatched element types -> E0304 */
    ASSERT_TRUE(write_text(wd_path, "fn main() { let _a = [1, true]; }\n"));
    ASSERT_NE(run_process_capture(argv, out, sizeof(out), err, sizeof(err)), 0);
    ASSERT_STR_CONTAINS(err, "E0304");

    /* 2. Use-after-move inside array literal -> E0402 */
    ASSERT_TRUE(write_text(wd_path,
                           "struct Res { id: i32 }\n"
                           "impl Res { fn drop(self: &mut Self) {} }\n"
                           "fn main() { let r = Res { id: 1 }; let _a = [r, r]; }\n"));
    ASSERT_NE(run_process_capture(argv, out, sizeof(out), err, sizeof(err)), 0);
    ASSERT_STR_CONTAINS(err, "E0402");

    unlink(wd_path);
    rmdir(dir);
}

int main(void) {
    RUN_TEST(test_e2e_lookup_tables_inline_index_for_and_dyn_array);
    RUN_TEST(test_e2e_owned_droppable_array_literal_no_double_drop);
    RUN_TEST(test_e2e_should_fail_array_literal_errors);
    return TEST_REPORT("array_lit_e2e");
}
