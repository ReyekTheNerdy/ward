#define _POSIX_C_SOURCE 200809L

#include "test_harness.h"

#include <errno.h>
#include <signal.h>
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

static int run_process_status(const char *const *argv, char *out_buf,
                              size_t out_size, char *err_buf, size_t err_size,
                              int *out_raw_status) {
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
    if (out_raw_status != NULL) {
        *out_raw_status = status;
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

TEST(test_e2e_v02_step3_slices_arrays_strings_and_for_iteration) {
    char tmpl[] = "/tmp/ward_v02_s3a_XXXXXX";
    char *dir = mkdtemp(tmpl);
    ASSERT_NOT_NULL(dir);

    char src_path[256];
    (void)snprintf(src_path, sizeof(src_path), "%s/slices.wd", dir);

    const char *src =
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "fn sum_slice(s: &[i32]) -> i32 {\n"
        "    var total: i32 = 0;\n"
        "    for v in s {\n"
        "        total = total + v;\n"
        "    }\n"
        "    return total;\n"
        "}\n"
        "fn add_each(ms: &mut [i32], delta: i32) {\n"
        "    for m in ms {\n"
        "        *m = *m + delta;\n"
        "    }\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    var arr: [i32; 5] = [1; 5];\n"
        "    arr[1] = 2;\n"
        "    arr[2] = 3;\n"
        "    arr[3] = 4;\n"
        "    arr[4] = 5;\n"
        "    add_each(&mut arr[1..4], 10);\n" /* arr = [1, 12, 13, 14, 5] */
        "    let mid: &[i32] = &arr[1..4];\n" /* [12, 13, 14] -> sum 39 */
        "    let head: &[i32] = arr[..2];\n"  /* [1, 12] -> len 2 */
        "    let tail: &[i32] = arr[3..];\n"  /* [14, 5] -> tail[1] = 5 */
        "    let full: &[i32] = arr[..];\n"   /* len 5 */
        "    let s: &str = \"Hello Ward\";\n"
        "    let word: &str = s[6..10];\n"    /* \"Ward\" -> len 4, word[0] = 'W' (87) */
        "    unsafe { puts(s.as_ptr()); }\n"
        "    let opt_w: Option<&str> = Some(word);\n"
        "    var extra: i32 = 0;\n"
        "    if let Some(w) = opt_w {\n"
        "        if w.len() == 4 && w[0] == 87 {\n"
        "            extra = 1;\n"
        "        }\n"
        "    }\n"
        "    if head.len() == 2 && full.len() == 5 && tail[1] == 5 && s.len() == 10 {\n"
        "        return sum_slice(mid) + extra;\n" /* 39 + 1 = 40 */
        "    }\n"
        "    return 1;\n"
        "}\n";
    ASSERT_TRUE(write_text_file(src_path, src));

    const char *argv[] = {get_ward_bin(), "run", src_path, NULL};
    char out_buf[1024];
    char err_buf[2048];
    int rc = run_process_status(argv, out_buf, sizeof(out_buf), err_buf,
                                sizeof(err_buf), NULL);

    ASSERT_EQ_INT(rc, 40);
    ASSERT_STREQ(out_buf, "Hello Ward\n");

    (void)unlink(src_path);
    (void)rmdir(dir);
}

TEST(test_e2e_v02_step3_oob_index_and_subslice_abort_cleanly) {
    char tmpl[] = "/tmp/ward_v02_s3b_XXXXXX";
    char *dir = mkdtemp(tmpl);
    ASSERT_NOT_NULL(dir);

    /* 1. Out-of-bounds slice index aborts with SIGABRT */
    char idx_src[256];
    char idx_bin[256];
    (void)snprintf(idx_src, sizeof(idx_src), "%s/oob_idx.wd", dir);
    (void)snprintf(idx_bin, sizeof(idx_bin), "%s/oob_idx_bin", dir);
    ASSERT_TRUE(write_text_file(
        idx_src,
        "fn get_at(s: &[i32], i: usize) -> i32 {\n"
        "    return s[i];\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let a: [i32; 3] = [10; 3];\n"
        "    return get_at(&a, 5);\n"
        "}\n"));

    const char *build_argv1[] = {get_ward_bin(), "build", idx_src, "-o",
                                 idx_bin, NULL};
    char out_buf[512];
    char err_buf[2048];
    int brc1 = run_process_status(build_argv1, out_buf, sizeof(out_buf),
                                  err_buf, sizeof(err_buf), NULL);
    ASSERT_EQ_INT(brc1, 0);

    const char *run_argv1[] = {idx_bin, NULL};
    int raw_status1 = 0;
    (void)run_process_status(run_argv1, out_buf, sizeof(out_buf), err_buf,
                             sizeof(err_buf), &raw_status1);
    ASSERT_TRUE(WIFSIGNALED(raw_status1) && WTERMSIG(raw_status1) == SIGABRT);

    /* 2. Out-of-bounds sub-slice range (end > len) aborts with SIGABRT */
    char sub_src[256];
    char sub_bin[256];
    (void)snprintf(sub_src, sizeof(sub_src), "%s/oob_sub.wd", dir);
    (void)snprintf(sub_bin, sizeof(sub_bin), "%s/oob_sub_bin", dir);
    ASSERT_TRUE(write_text_file(
        sub_src,
        "fn main() -> i32 {\n"
        "    let a: [i32; 3] = [10; 3];\n"
        "    let s: &[i32] = &a;\n"
        "    let bad: &[i32] = s[1..5];\n"
        "    return bad[0];\n"
        "}\n"));

    const char *build_argv2[] = {get_ward_bin(), "build", sub_src, "-o",
                                 sub_bin, NULL};
    int brc2 = run_process_status(build_argv2, out_buf, sizeof(out_buf),
                                  err_buf, sizeof(err_buf), NULL);
    ASSERT_EQ_INT(brc2, 0);

    const char *run_argv2[] = {sub_bin, NULL};
    int raw_status2 = 0;
    (void)run_process_status(run_argv2, out_buf, sizeof(out_buf), err_buf,
                             sizeof(err_buf), &raw_status2);
    ASSERT_TRUE(WIFSIGNALED(raw_status2) && WTERMSIG(raw_status2) == SIGABRT);

    /* 3. Inverted sub-slice range (start > end) aborts with SIGABRT */
    char inv_src[256];
    char inv_bin[256];
    (void)snprintf(inv_src, sizeof(inv_src), "%s/oob_inv.wd", dir);
    (void)snprintf(inv_bin, sizeof(inv_bin), "%s/oob_inv_bin", dir);
    ASSERT_TRUE(write_text_file(
        inv_src,
        "fn main() -> i32 {\n"
        "    let s: &str = \"abc\";\n"
        "    let bad: &str = s[2..1];\n"
        "    return bad.len() as i32;\n"
        "}\n"));

    const char *build_argv3[] = {get_ward_bin(), "build", inv_src, "-o",
                                 inv_bin, NULL};
    int brc3 = run_process_status(build_argv3, out_buf, sizeof(out_buf),
                                  err_buf, sizeof(err_buf), NULL);
    ASSERT_EQ_INT(brc3, 0);

    const char *run_argv3[] = {inv_bin, NULL};
    int raw_status3 = 0;
    (void)run_process_status(run_argv3, out_buf, sizeof(out_buf), err_buf,
                             sizeof(err_buf), &raw_status3);
    ASSERT_TRUE(WIFSIGNALED(raw_status3) && WTERMSIG(raw_status3) == SIGABRT);

    (void)unlink(idx_src);
    (void)unlink(idx_bin);
    (void)unlink(sub_src);
    (void)unlink(sub_bin);
    (void)unlink(inv_src);
    (void)unlink(inv_bin);
    (void)rmdir(dir);
}

int main(void) {
    RUN_TEST(test_e2e_v02_step3_slices_arrays_strings_and_for_iteration);
    RUN_TEST(test_e2e_v02_step3_oob_index_and_subslice_abort_cleanly);
    return TEST_REPORT("v02_step3_e2e");
}
