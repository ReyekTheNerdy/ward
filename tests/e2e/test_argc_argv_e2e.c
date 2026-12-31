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

TEST(test_e2e_main_argc_argv_and_ward_run_forwarding) {
    char dir_tmpl[] = "/tmp/ward_e2e_argv_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    char bin_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/args.wd", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/args_bin", dir);

    ASSERT_TRUE(write_text(
        wd_path,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "\n"
        "fn main(argc: i32, argv: *const *const u8) -> i32 {\n"
        "    var i: i32 = 1;\n"
        "    while i < argc {\n"
        "        let arg: *const u8 = unsafe { argv.add(i as usize).read() };\n"
        "        let _ = unsafe { puts(arg) };\n"
        "        i = i + 1;\n"
        "    }\n"
        "    return argc;\n"
        "}\n"));

    char out[1024];
    char err[1024];

    /* 1. Forwarded arguments via `ward run <file> -- ...` */
    const char *run_argv[] = {get_ward_bin(), "run", wd_path, "--",
                              "hello", "-v", "--flag=42", NULL};
    int rc = run_process_capture(run_argv, out, sizeof(out), err, sizeof(err));
    if (rc != 4) {
        fprintf(stderr, "ward run failed (rc=%d):\nout:%s\nerr:%s\n", rc, out,
                err);
    }
    ASSERT_EQ_INT(rc, 4);
    ASSERT_STREQ(out, "hello\n-v\n--flag=42\n");
    ASSERT_STREQ(err, "");

    /* 2. Built binary invoked directly with CLI arguments */
    const char *build_argv[] = {get_ward_bin(), "build", wd_path, "-o",
                                bin_path, NULL};
    int brc =
        run_process_capture(build_argv, out, sizeof(out), err, sizeof(err));
    ASSERT_EQ_INT(brc, 0);
    ASSERT_STREQ(err, "");

    const char *exec_argv[] = {bin_path, "one", "two", NULL};
    int erc =
        run_process_capture(exec_argv, out, sizeof(out), err, sizeof(err));
    ASSERT_EQ_INT(erc, 3);
    ASSERT_STREQ(out, "one\ntwo\n");
    ASSERT_STREQ(err, "");

    unlink(bin_path);
    unlink(wd_path);
    rmdir(dir);
}

TEST(test_e2e_runtime_ward_argc_argv_from_library_scroll) {
    char dir_tmpl[] = "/tmp/ward_e2e_rt_argv_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char env_dir[320], env_src[352], app_dir[320], app_src[352];
    char p[512];
    snprintf(env_dir, sizeof(env_dir), "%s/envlib", dir);
    snprintf(env_src, sizeof(env_src), "%s/src", env_dir);
    snprintf(app_dir, sizeof(app_dir), "%s/app", dir);
    snprintf(app_src, sizeof(app_src), "%s/src", app_dir);

    ASSERT_EQ_INT(mkdir(env_dir, 0755), 0);
    ASSERT_EQ_INT(mkdir(env_src, 0755), 0);
    ASSERT_EQ_INT(mkdir(app_dir, 0755), 0);
    ASSERT_EQ_INT(mkdir(app_src, 0755), 0);

    snprintf(p, sizeof(p), "%s/scroll.toml", env_dir);
    ASSERT_TRUE(write_text(p,
                           "[scroll]\n"
                           "name = \"envlib\"\n"
                           "version = \"0.1.0\"\n"));

    snprintf(p, sizeof(p), "%s/lib.wd", env_src);
    ASSERT_TRUE(write_text(
        p,
        "extern \"C\" fn ward_argc() -> i32;\n"
        "extern \"C\" fn ward_argv() -> *const *const u8;\n"
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "\n"
        "pub fn arg_count() -> i32 {\n"
        "    return unsafe { ward_argc() };\n"
        "}\n"
        "\n"
        "pub fn print_args() {\n"
        "    let n: i32 = unsafe { ward_argc() };\n"
        "    let argv: *const *const u8 = unsafe { ward_argv() };\n"
        "    var i: i32 = 1;\n"
        "    while i < n {\n"
        "        let s: *const u8 = unsafe { argv.add(i as usize).read() };\n"
        "        let _ = unsafe { puts(s) };\n"
        "        i = i + 1;\n"
        "    }\n"
        "}\n"));

    snprintf(p, sizeof(p), "%s/scroll.toml", app_dir);
    ASSERT_TRUE(write_text(p,
                           "[scroll]\n"
                           "name = \"app\"\n"
                           "version = \"0.1.0\"\n"
                           "\n"
                           "[dependencies]\n"
                           "envlib = { path = \"../envlib\" }\n"));

    snprintf(p, sizeof(p), "%s/main.wd", app_src);
    ASSERT_TRUE(write_text(
        p,
        "use envlib::{arg_count, print_args};\n"
        "\n"
        "fn main() -> i32 {\n"
        "    print_args();\n"
        "    return arg_count();\n"
        "}\n"));

    char out[1024];
    char err[1024];
    const char *run_argv[] = {get_ward_bin(), "run", app_dir, "--",
                              "foo", "bar", NULL};
    int rc = run_process_capture(run_argv, out, sizeof(out), err, sizeof(err));
    if (rc != 3) {
        fprintf(stderr, "scroll run failed (rc=%d):\nout:%s\nerr:%s\n", rc, out,
                err);
    }
    ASSERT_EQ_INT(rc, 3);
    ASSERT_STREQ(out, "foo\nbar\n");
    ASSERT_STREQ(err, "");

    /* Cleanup via ward clean + rmdir */
    const char *clean_argv[] = {get_ward_bin(), "clean", app_dir, NULL};
    (void)run_process_capture(clean_argv, out, sizeof(out), err, sizeof(err));
    snprintf(p, sizeof(p), "%s/main.wd", app_src);
    unlink(p);
    snprintf(p, sizeof(p), "%s/scroll.toml", app_dir);
    unlink(p);
    rmdir(app_src);
    rmdir(app_dir);
    snprintf(p, sizeof(p), "%s/lib.wd", env_src);
    unlink(p);
    snprintf(p, sizeof(p), "%s/scroll.toml", env_dir);
    unlink(p);
    rmdir(env_src);
    rmdir(env_dir);
    rmdir(dir);
}

int main(void) {
    RUN_TEST(test_e2e_main_argc_argv_and_ward_run_forwarding);
    RUN_TEST(test_e2e_runtime_ward_argc_argv_from_library_scroll);
    return TEST_REPORT("argc_argv_e2e");
}
