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

    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    return -1;
}

TEST(test_e2e_ward_run_returns_42) {
    char dir_tmpl[] = "/tmp/ward_e2e_run_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/hello.wd", dir);
    FILE *f = fopen(wd_path, "w");
    ASSERT_NOT_NULL(f);
    fputs("fn main() -> i32 { 42 }\n", f);
    fclose(f);

    const char *argv[] = {get_ward_bin(), "run", wd_path, NULL};
    char out[256];
    char err[512];
    int code = run_process_capture(argv, out, sizeof(out), err, sizeof(err));

    unlink(wd_path);
    rmdir(dir);

    ASSERT_EQ_INT(code, 42);
    ASSERT_STREQ(err, "");
}

TEST(test_e2e_ward_build_produces_working_binary) {
    char dir_tmpl[] = "/tmp/ward_e2e_build_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    char bin_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/app.wd", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/app_bin", dir);

    FILE *f = fopen(wd_path, "w");
    ASSERT_NOT_NULL(f);
    fputs("fn main() -> i32 { 42 }\n", f);
    fclose(f);

    const char *build_argv[] = {get_ward_bin(), "build", wd_path, "-o",
                                bin_path, NULL};
    char out[256];
    char err[512];
    int build_code =
        run_process_capture(build_argv, out, sizeof(out), err, sizeof(err));
    ASSERT_EQ_INT(build_code, 0);
    ASSERT_STREQ(err, "");

    const char *run_argv[] = {bin_path, NULL};
    int prog_code =
        run_process_capture(run_argv, out, sizeof(out), err, sizeof(err));

    unlink(wd_path);
    unlink(bin_path);
    rmdir(dir);

    ASSERT_EQ_INT(prog_code, 42);
}

TEST(test_e2e_ward_emit_modes) {
    char dir_tmpl[] = "/tmp/ward_e2e_emit_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/emit.wd", dir);
    FILE *f = fopen(wd_path, "w");
    ASSERT_NOT_NULL(f);
    fputs("fn main() {}\n", f);
    fclose(f);

    char out[2048];
    char err[512];

    const char *argv_c[] = {get_ward_bin(), "build", wd_path, "--emit=c", NULL};
    int rc_c = run_process_capture(argv_c, out, sizeof(out), err, sizeof(err));
    ASSERT_EQ_INT(rc_c, 0);
    ASSERT_STR_CONTAINS(out, "static void ward_main(void)");
    ASSERT_STR_CONTAINS(out, "int main(int argc, char **argv)");

    const char *argv_ast[] = {get_ward_bin(), "build", wd_path, "--emit=ast",
                              NULL};
    int rc_ast =
        run_process_capture(argv_ast, out, sizeof(out), err, sizeof(err));
    ASSERT_EQ_INT(rc_ast, 0);
    ASSERT_STREQ(out,
                 "(module\n"
                 "  (fn main () -> ()\n"
                 "    (block))\n"
                 ")\n");

    const char *argv_mir[] = {get_ward_bin(), "build", wd_path, "--emit=mir",
                              NULL};
    int rc_mir =
        run_process_capture(argv_mir, out, sizeof(out), err, sizeof(err));
    ASSERT_EQ_INT(rc_mir, 0);
    ASSERT_STREQ(out,
                 "fn main() -> () {\n"
                 "    let mut _0: ();\n"
                 "\n"
                 "    bb0: {\n"
                 "        return;\n"
                 "    }\n"
                 "}\n");

    /* Syntax error must fail --emit=ast with diagnostic E0201. */
    char bad_wd[256];
    snprintf(bad_wd, sizeof(bad_wd), "%s/bad.wd", dir);
    f = fopen(bad_wd, "w");
    ASSERT_NOT_NULL(f);
    fputs("fn broken( -> i32 {}\n", f);
    fclose(f);

    const char *argv_bad_ast[] = {get_ward_bin(), "build", bad_wd, "--emit=ast",
                                  NULL};
    int rc_bad =
        run_process_capture(argv_bad_ast, out, sizeof(out), err, sizeof(err));
    ASSERT_NE(rc_bad, 0);
    ASSERT_STR_CONTAINS(err, "error[E0201]");

    unlink(bad_wd);
    unlink(wd_path);
    rmdir(dir);
}

TEST(test_e2e_ward_error_cases) {
    char out[256];
    char err[512];

    const char *argv_bad_cmd[] = {get_ward_bin(), "bogus", "x.wd", NULL};
    int rc1 =
        run_process_capture(argv_bad_cmd, out, sizeof(out), err, sizeof(err));
    ASSERT_NE(rc1, 0);
    ASSERT_STR_CONTAINS(err, "unknown command");

    const char *argv_missing[] = {get_ward_bin(), "run",
                                  "/tmp/ward_nonexistent_file_987654.wd", NULL};
    int rc2 =
        run_process_capture(argv_missing, out, sizeof(out), err, sizeof(err));
    ASSERT_NE(rc2, 0);
    ASSERT_STR_CONTAINS(err, "could not read input file");

    /* Semantic error (mutating `let`) must fail compilation with E0305. */
    char dir_tmpl[] = "/tmp/ward_e2e_sema_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);
    char wd_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/bad_mut.wd", dir);
    FILE *f = fopen(wd_path, "w");
    ASSERT_NOT_NULL(f);
    fputs("fn main() -> i32 { let x = 1; x = 2; return x; }\n", f);
    fclose(f);

    const char *argv_sema[] = {get_ward_bin(), "run", wd_path, NULL};
    int rc3 =
        run_process_capture(argv_sema, out, sizeof(out), err, sizeof(err));
    unlink(wd_path);
    rmdir(dir);

    ASSERT_NE(rc3, 0);
    ASSERT_STR_CONTAINS(err, "error[E0305]");
}

TEST(test_e2e_ward_help_and_version) {
    char out[2048];
    char err[512];

    const char *argv_help[] = {get_ward_bin(), "--help", NULL};
    int rc_help =
        run_process_capture(argv_help, out, sizeof(out), err, sizeof(err));
    ASSERT_EQ_INT(rc_help, 0);
    ASSERT_STREQ(err, "");
    ASSERT_STR_CONTAINS(out, "Usage:");
    ASSERT_STR_CONTAINS(out, "-h, --help");
    ASSERT_STR_CONTAINS(out, "-V, --version");

    char out_short[2048];
    const char *argv_h[] = {get_ward_bin(), "-h", NULL};
    int rc_h = run_process_capture(argv_h, out_short, sizeof(out_short), err,
                                   sizeof(err));
    ASSERT_EQ_INT(rc_h, 0);
    ASSERT_STREQ(err, "");
    ASSERT_STREQ(out_short, out);

    const char *argv_sub_h[] = {get_ward_bin(), "build", "-h", NULL};
    int rc_sub_h = run_process_capture(argv_sub_h, out_short, sizeof(out_short),
                                       err, sizeof(err));
    ASSERT_EQ_INT(rc_sub_h, 0);
    ASSERT_STREQ(err, "");
    ASSERT_STREQ(out_short, out);

    const char *argv_ver[] = {get_ward_bin(), "--version", NULL};
    int rc_ver =
        run_process_capture(argv_ver, out, sizeof(out), err, sizeof(err));
    ASSERT_EQ_INT(rc_ver, 0);
    ASSERT_STREQ(err, "");
    ASSERT_STR_CONTAINS(out, "ward ");

    const char *argv_V[] = {get_ward_bin(), "-V", NULL};
    int rc_V = run_process_capture(argv_V, out_short, sizeof(out_short), err,
                                   sizeof(err));
    ASSERT_EQ_INT(rc_V, 0);
    ASSERT_STREQ(err, "");
    ASSERT_STREQ(out_short, out);
}

int main(void) {
    RUN_TEST(test_e2e_ward_run_returns_42);
    RUN_TEST(test_e2e_ward_build_produces_working_binary);
    RUN_TEST(test_e2e_ward_emit_modes);
    RUN_TEST(test_e2e_ward_error_cases);
    RUN_TEST(test_e2e_ward_help_and_version);
    return TEST_REPORT("m0_e2e");
}
