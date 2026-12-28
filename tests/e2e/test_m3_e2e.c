#define _POSIX_C_SOURCE 200809L

#include "test_harness.h"

#include <dirent.h>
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

static bool has_wd_ext(const char *name) {
    size_t len = strlen(name);
    return len > 3 && strcmp(name + len - 3, ".wd") == 0;
}

static void trim_newline(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r')) {
        s[--len] = '\0';
    }
}

static int cmp_str_ptrs(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

TEST(test_m3_should_fail_borrowck_suite) {
    const char *dir_path = "tests/should_fail/borrowck";
    DIR *dir = opendir(dir_path);
    ASSERT_NOT_NULL(dir);

    char *files[128];
    size_t file_count = 0;

    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        if (!has_wd_ext(ent->d_name)) {
            continue;
        }
        ASSERT_TRUE(file_count < 128);
        size_t nlen = strlen(ent->d_name);
        char *copy = malloc(nlen + 1);
        ASSERT_NOT_NULL(copy);
        memcpy(copy, ent->d_name, nlen + 1);
        files[file_count++] = copy;
    }
    closedir(dir);

    qsort(files, file_count, sizeof(char *), cmp_str_ptrs);

    /* Milestone 3 Exit Criterion: at least 25 negative borrowck `.wd` tests */
    ASSERT_TRUE(file_count >= 25);

    size_t verified = 0;
    for (size_t i = 0; i < file_count; i++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", dir_path, files[i]);

        FILE *f = fopen(path, "rb");
        ASSERT_NOT_NULL(f);

        char expect_code[512] = "";
        char expect_line[512] = "";
        char expect_msg[512] = "";
        char line[512];

        for (int ln = 0; ln < 5 && fgets(line, sizeof(line), f) != NULL; ln++) {
            trim_newline(line);
            if (strncmp(line, "// expect-code: ", 16) == 0) {
                snprintf(expect_code, sizeof(expect_code), "%s", line + 16);
            } else if (strncmp(line, "// expect-line: ", 16) == 0) {
                snprintf(expect_line, sizeof(expect_line), "%s", line + 16);
            } else if (strncmp(line, "// expect-msg: ", 15) == 0) {
                snprintf(expect_msg, sizeof(expect_msg), "%s", line + 15);
            }
        }
        fclose(f);

        ASSERT_TRUE(expect_code[0] != '\0');
        ASSERT_TRUE(expect_line[0] != '\0');
        ASSERT_TRUE(expect_msg[0] != '\0');

        char out[1024];
        char err[2048];
        const char *argv[] = {get_ward_bin(), "build", path, "--emit=c", NULL};
        int rc = run_process_capture(argv, out, sizeof(out), err, sizeof(err));

        char expected_tag[544];
        snprintf(expected_tag, sizeof(expected_tag), "error[%s]", expect_code);
        char expected_loc[1040];
        snprintf(expected_loc, sizeof(expected_loc), "%s:%s:", path,
                 expect_line);

        if (rc == 0 || strstr(err, expected_tag) == NULL ||
            strstr(err, expected_loc) == NULL ||
            strstr(err, expect_msg) == NULL) {
            fprintf(stderr,
                    "    should_fail mismatch in %s (rc=%d):\n"
                    "      expected tag: %s\n"
                    "      expected loc: %s\n"
                    "      expected msg: %s\n"
                    "      actual stderr:\n%s\n",
                    path, rc, expected_tag, expected_loc, expect_msg, err);
            for (size_t k = 0; k < file_count; k++) {
                free(files[k]);
            }
            ASSERT_TRUE(false);
        }
        verified++;
    }

    for (size_t k = 0; k < file_count; k++) {
        free(files[k]);
    }
    ASSERT_EQ_SIZE(verified, file_count);
}

TEST(test_m3_e2e_positive_lifetimes_and_borrowck_example) {
    char out[256];
    char err[1024];

    const char *argv[] = {get_ward_bin(), "run",
                          "examples/borrowck_lifetimes.wd", NULL};
    int code = run_process_capture(argv, out, sizeof(out), err, sizeof(err));
    ASSERT_STREQ(err, "");
    ASSERT_EQ_INT(code, 42);
}

int main(void) {
    RUN_TEST(test_m3_should_fail_borrowck_suite);
    RUN_TEST(test_m3_e2e_positive_lifetimes_and_borrowck_example);
    return TEST_REPORT("m3_e2e");
}
