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

TEST(test_e2e_v02_step2_loop_drops_on_break_and_continue) {
    char tmpl[] = "/tmp/ward_v02_s2_XXXXXX";
    char *dir = mkdtemp(tmpl);
    ASSERT_NOT_NULL(dir);

    char src_path[256];
    (void)snprintf(src_path, sizeof(src_path), "%s/loop_drops.wd", dir);

    const char *src =
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "struct Res { tag: *const u8 }\n"
        "impl Res {\n"
        "    fn drop(self: &mut Self) {\n"
        "        unsafe { puts(self.tag); }\n"
        "    }\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let outer = Res { tag: \"outer\" };\n"
        "    var sum: i32 = 0;\n"
        "    for i in 0..5 {\n"
        "        let iter_res = Res { tag: \"for_iter\" };\n"
        "        if i == 1 {\n"
        "            let skip_res = Res { tag: \"for_cont\" };\n"
        "            continue;\n"
        "        }\n"
        "        if i == 3 {\n"
        "            let stop_res = Res { tag: \"for_break\" };\n"
        "            break;\n"
        "        }\n"
        "        sum = sum + i;\n"
        "    }\n"
        "    var w: i32 = 0;\n"
        "    while w < 4 {\n"
        "        w = w + 1;\n"
        "        let w_res = Res { tag: \"while_iter\" };\n"
        "        if w == 2 {\n"
        "            continue;\n"
        "        }\n"
        "        if w == 3 {\n"
        "            break;\n"
        "        }\n"
        "        sum = sum + 10;\n"
        "    }\n"
        "    return sum;\n"
        "}\n";
    ASSERT_TRUE(write_text_file(src_path, src));

    const char *argv[] = {get_ward_bin(), "run", src_path, NULL};
    char out_buf[2048];
    char err_buf[2048];
    int rc = run_process_capture(argv, out_buf, sizeof(out_buf), err_buf,
                                 sizeof(err_buf));

    /* for: i=0 (+0), i=1 (cont), i=2 (+2), i=3 (break) => 2
     * while: w=1 (+10), w=2 (cont), w=3 (break) => 10
     * total = 12 */
    ASSERT_EQ_INT(rc, 12);
    ASSERT_STREQ(out_buf,
                 "for_iter\n"   /* i=0 normal end */
                 "for_cont\n"   /* i=1 inner drop before continue */
                 "for_iter\n"   /* i=1 outer loop-local drop before continue */
                 "for_iter\n"   /* i=2 normal end */
                 "for_break\n"  /* i=3 inner drop before break */
                 "for_iter\n"   /* i=3 outer loop-local drop before break */
                 "while_iter\n" /* w=1 normal end */
                 "while_iter\n" /* w=2 drop before continue */
                 "while_iter\n" /* w=3 drop before break */
                 "outer\n");    /* outer dropped at return */

    (void)unlink(src_path);
    (void)rmdir(dir);
}

TEST(test_e2e_v02_step2_for_arrays_match_or_and_comptime_for) {
    char tmpl[] = "/tmp/ward_v02_s2b_XXXXXX";
    char *dir = mkdtemp(tmpl);
    ASSERT_NOT_NULL(dir);

    char src_path[256];
    (void)snprintf(src_path, sizeof(src_path), "%s/control_flow.wd", dir);

    const char *src =
        "enum Kind { A, B, C, D }\n"
        "const CT_SUM: i32 = comptime {\n"
        "    var acc: i32 = 0;\n"
        "    for i in 0..6 {\n"
        "        if i == 2 { continue; }\n"
        "        if i == 5 { break; }\n"
        "        acc = acc + i;\n"
        "    }\n"
        "    acc\n"
        "};\n"
        "fn classify_kind(k: Kind) -> i32 {\n"
        "    return match k {\n"
        "        Kind::A | Kind::C => 3,\n"
        "        Kind::B | Kind::D => 7,\n"
        "    };\n"
        "}\n"
        "fn classify_num(x: i32) -> i32 {\n"
        "    return match x {\n"
        "        1 | 2 | 3 => 10,\n"
        "        4 | 5 => 20,\n"
        "        _ => 1,\n"
        "    };\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let arr: [i32; 4] = [2; 4];\n"
        "    var total: i32 = CT_SUM;\n" /* 0 + 1 + 3 + 4 = 8 */
        "    for v in arr {\n"
        "        total = total + v;\n" /* +8 => 16 */
        "    }\n"
        "    for r in &arr {\n"
        "        total = total + *r;\n" /* +8 => 24 */
        "    }\n"
        "    total = total + classify_kind(Kind::C);\n" /* +3 => 27 */
        "    total = total + classify_kind(Kind::D);\n" /* +7 => 34 */
        "    total = total + classify_num(2);\n"        /* +10 => 44 */
        "    total = total + classify_num(99);\n"       /* +1 => 45 */
        "    return total;\n"
        "}\n";
    ASSERT_TRUE(write_text_file(src_path, src));

    const char *argv[] = {get_ward_bin(), "run", src_path, NULL};
    char out_buf[1024];
    char err_buf[2048];
    int rc = run_process_capture(argv, out_buf, sizeof(out_buf), err_buf,
                                 sizeof(err_buf));

    ASSERT_EQ_INT(rc, 45);

    (void)unlink(src_path);
    (void)rmdir(dir);
}

TEST(test_e2e_v02_step2_nested_loops_and_conditional_move_drop) {
    char tmpl[] = "/tmp/ward_v02_s2c_XXXXXX";
    char *dir = mkdtemp(tmpl);
    ASSERT_NOT_NULL(dir);

    char src_path[256];
    (void)snprintf(src_path, sizeof(src_path), "%s/nested_drops.wd", dir);

    const char *src =
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "struct Res { tag: *const u8 }\n"
        "impl Res {\n"
        "    fn drop(self: &mut Self) {\n"
        "        unsafe { puts(self.tag); }\n"
        "    }\n"
        "}\n"
        "fn consume(r: Res) {}\n"
        "fn main() -> i32 {\n"
        "    var count: i32 = 0;\n"
        "    for i in 0..2 {\n"
        "        let out_r = Res { tag: \"outer_loop\" };\n"
        "        for j in 0..3 {\n"
        "            let in_r = Res { tag: \"inner_loop\" };\n"
        "            if j == 0 {\n"
        "                consume(in_r);\n" /* dropped inside consume */
        "                continue;\n"       /* in_r already moved, NOT double-dropped */
        "            }\n"
        "            count = count + 1;\n"
        "            if j == 1 {\n"
        "                break;\n" /* drops in_r once, exits inner loop ONLY */
        "            }\n"
        "        }\n"
        "        count = count + 10;\n"
        "    }\n"
        "    return count;\n"
        "}\n";
    ASSERT_TRUE(write_text_file(src_path, src));

    const char *argv[] = {get_ward_bin(), "run", src_path, NULL};
    char out_buf[2048];
    char err_buf[2048];
    int rc = run_process_capture(argv, out_buf, sizeof(out_buf), err_buf,
                                 sizeof(err_buf));

    /* Each outer iter: j=0 (consume->drop, continue), j=1 (+1, break->drop), +10
     * 2 outer iters => (1 + 10) * 2 = 22 */
    ASSERT_EQ_INT(rc, 22);
    ASSERT_STREQ(out_buf,
                 "inner_loop\n" /* i=0, j=0 consume */
                 "inner_loop\n" /* i=0, j=1 break */
                 "outer_loop\n" /* i=0 end */
                 "inner_loop\n" /* i=1, j=0 consume */
                 "inner_loop\n" /* i=1, j=1 break */
                 "outer_loop\n" /* i=1 end */);

    (void)unlink(src_path);
    (void)rmdir(dir);
}

int main(void) {
    RUN_TEST(test_e2e_v02_step2_loop_drops_on_break_and_continue);
    RUN_TEST(test_e2e_v02_step2_for_arrays_match_or_and_comptime_for);
    RUN_TEST(test_e2e_v02_step2_nested_loops_and_conditional_move_drop);
    return TEST_REPORT("v02_step2_e2e");
}
