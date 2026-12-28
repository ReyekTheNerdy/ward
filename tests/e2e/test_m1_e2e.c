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

TEST(test_m1_e2e_while_sum_exit_code) {
    char out[256];
    char err[512];

    const char *argv[] = {get_ward_bin(), "run", "examples/sum_loop.wd", NULL};
    int code = run_process_capture(argv, out, sizeof(out), err, sizeof(err));
    ASSERT_STREQ(err, "");
    ASSERT_EQ_INT(code, 45);
}

TEST(test_m1_e2e_extern_c_puts_hello_from_ward) {
    char out[256];
    char err[512];

    const char *argv[] = {get_ward_bin(), "run", "examples/hello_ffi.wd", NULL};
    int code = run_process_capture(argv, out, sizeof(out), err, sizeof(err));
    ASSERT_STREQ(err, "");
    ASSERT_EQ_INT(code, 0);
    ASSERT_STREQ(out, "Hello from Ward\n");
}

TEST(test_m1_e2e_fibonacci_and_logic_examples) {
    char out[256];
    char err[512];

    const char *argv_fib[] = {get_ward_bin(), "run", "examples/fibonacci.wd",
                              NULL};
    int fib_code =
        run_process_capture(argv_fib, out, sizeof(out), err, sizeof(err));
    ASSERT_STREQ(err, "");
    ASSERT_EQ_INT(fib_code, 55);

    const char *argv_logic[] = {get_ward_bin(), "run",
                                "examples/logic_and_types.wd", NULL};
    int logic_code =
        run_process_capture(argv_logic, out, sizeof(out), err, sizeof(err));
    ASSERT_STREQ(err, "");
    ASSERT_EQ_INT(logic_code, 42);
}

TEST(test_m1_e2e_build_and_emit_c) {
    char dir_tmpl[] = "/tmp/ward_m1_build_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char bin_path[256];
    snprintf(bin_path, sizeof(bin_path), "%s/sum_bin", dir);

    char out[4096];
    char err[512];

    const char *argv_emit_c[] = {get_ward_bin(), "build",
                                 "examples/sum_loop.wd", "--emit=c", NULL};
    int emit_rc =
        run_process_capture(argv_emit_c, out, sizeof(out), err, sizeof(err));
    ASSERT_EQ_INT(emit_rc, 0);
    ASSERT_STREQ(err, "");
    ASSERT_STR_CONTAINS(out, "static int32_t ward_main(void)");
    ASSERT_STR_CONTAINS(out, "goto bb1;");
    ASSERT_STR_CONTAINS(out, "return (int)ward_main();");

    const char *argv_build[] = {get_ward_bin(), "build", "examples/sum_loop.wd",
                                "-o", bin_path, NULL};
    int build_rc =
        run_process_capture(argv_build, out, sizeof(out), err, sizeof(err));
    ASSERT_EQ_INT(build_rc, 0);
    ASSERT_STREQ(err, "");

    const char *argv_run_bin[] = {bin_path, NULL};
    int prog_rc =
        run_process_capture(argv_run_bin, out, sizeof(out), err, sizeof(err));

    unlink(bin_path);
    rmdir(dir);

    ASSERT_EQ_INT(prog_rc, 45);
}

int main(void) {
    RUN_TEST(test_m1_e2e_while_sum_exit_code);
    RUN_TEST(test_m1_e2e_extern_c_puts_hello_from_ward);
    RUN_TEST(test_m1_e2e_fibonacci_and_logic_examples);
    RUN_TEST(test_m1_e2e_build_and_emit_c);
    return TEST_REPORT("m1_e2e");
}
