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

static int run_process_capture(const char *const *argv, bool use_path,
                               char *out_buf, size_t out_size, char *err_buf,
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

        if (use_path) {
            execvp(argv[0], (char *const *)argv);
        } else {
            execv(argv[0], (char *const *)argv);
        }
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

static bool write_all_file(const char *path, const char *content) {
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

TEST(test_m2_e2e_deterministic_drops) {
    char out[1024];
    char err[1024];

    const char *argv[] = {get_ward_bin(), "run",
                          "examples/deterministic_drops.wd", NULL};
    int code =
        run_process_capture(argv, false, out, sizeof(out), err, sizeof(err));
    ASSERT_STREQ(err, "");
    ASSERT_EQ_INT(code, 0);

    const char *expected =
        /* normal_scope: reverse declaration order */
        "dropped 2\n"
        "dropped 1\n"
        /* conditional_move(true, 3): moved into consume -> dropped before "after if", NOT double-dropped */
        "dropped 3\n"
        "after if\n"
        /* conditional_move(false, 4): not moved -> dropped after "after if" at scope exit */
        "after if\n"
        "dropped 4\n"
        /* early_try: ? fails after first(5) and second(6); third(7) never constructed */
        "dropped 6\n"
        "dropped 5\n"
        /* option_drop(true) drops Some(8); option_drop(false) drops nothing */
        "dropped 8\n";
    ASSERT_STREQ(out, expected);
}

TEST(test_m2_e2e_npo_and_c_ffi_getenv) {
    char dir_tmpl[] = "/tmp/ward_m2_npo_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/getenv_npo.wd", dir);

    const char *src =
        "extern \"C\" fn getenv(name: *const u8) -> Option<&u8>;\n"
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "fn main() -> i32 {\n"
        "    let missing: Option<&u8> = unsafe { getenv(\"WARD_TEST_MISSING_ENV_987654\") };\n"
        "    match missing {\n"
        "        Some(_) => { unsafe { puts(\"missing:some\"); } }\n"
        "        None => { unsafe { puts(\"missing:none\"); } }\n"
        "    }\n"
        "    let path: Option<&u8> = unsafe { getenv(\"PATH\") };\n"
        "    let ok: bool = match path {\n"
        "        Some(first) => *first != 0,\n"
        "        None => false,\n"
        "    };\n"
        "    if ok {\n"
        "        unsafe { puts(\"path:some\"); }\n"
        "        return 0;\n"
        "    }\n"
        "    return 1;\n"
        "}\n";
    ASSERT_TRUE(write_all_file(wd_path, src));

    char c_out[8192];
    char err[1024];
    const char *argv_emit[] = {get_ward_bin(), "build", wd_path, "--emit=c",
                               NULL};
    int emit_rc = run_process_capture(argv_emit, false, c_out, sizeof(c_out),
                                      err, sizeof(err));
    ASSERT_EQ_INT(emit_rc, 0);
    ASSERT_STREQ(err, "");
    /* Zero-wrapper C FFI: getenv returns `const uint8_t *` directly and compares against NULL */
    ASSERT_STR_CONTAINS(c_out, "extern const uint8_t *getenv(const uint8_t *_1);");
    ASSERT_STR_CONTAINS(c_out, "!= NULL ? 1 : 0");

    char out[256];
    const char *argv_run[] = {get_ward_bin(), "run", wd_path, NULL};
    int run_rc = run_process_capture(argv_run, false, out, sizeof(out), err,
                                     sizeof(err));

    unlink(wd_path);
    rmdir(dir);

    ASSERT_STREQ(err, "");
    ASSERT_EQ_INT(run_rc, 0);
    ASSERT_STREQ(out, "missing:none\npath:some\n");
}

TEST(test_m2_e2e_zst_result_strict_c11_and_sanitizers) {
    char dir_tmpl[] = "/tmp/ward_m2_zst_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    char c_path[256];
    char bin_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/zst_result.wd", dir);
    snprintf(c_path, sizeof(c_path), "%s/zst_result.c", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/zst_result_bin", dir);

    const char *src =
        "fn check_step(ok: bool, err_code: i32) -> Result<(), i32> {\n"
        "    if !ok {\n"
        "        return Err(err_code);\n"
        "    }\n"
        "    return Ok(());\n"
        "}\n"
        "fn run_pipeline(first_ok: bool, second_ok: bool) -> Result<(), i32> {\n"
        "    check_step(first_ok, 11)?;\n"
        "    check_step(second_ok, 22)?;\n"
        "    return Ok(());\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let r_ok: Result<(), i32> = run_pipeline(true, true);\n"
        "    let r_err1: Result<(), i32> = run_pipeline(false, true);\n"
        "    let r_err2: Result<(), i32> = run_pipeline(true, false);\n"
        "    let a: i32 = match r_ok {\n"
        "        Ok(_) => 1,\n"
        "        Err(e) => e,\n"
        "    };\n"
        "    let b: i32 = match r_err1 {\n"
        "        Ok(_) => 0,\n"
        "        Err(e) => e,\n"
        "    };\n"
        "    let c: i32 = match r_err2 {\n"
        "        Ok(_) => 0,\n"
        "        Err(e) => e,\n"
        "    };\n"
        "    if a == 1 && b == 11 && c == 22 {\n"
        "        return 0;\n"
        "    }\n"
        "    return 1;\n"
        "}\n";
    ASSERT_TRUE(write_all_file(wd_path, src));

    /* 1. Emit C11 via ward */
    char c_out[16384];
    char err[2048];
    const char *argv_emit[] = {get_ward_bin(), "build", wd_path, "--emit=c",
                               NULL};
    int emit_rc = run_process_capture(argv_emit, false, c_out, sizeof(c_out),
                                      err, sizeof(err));
    ASSERT_EQ_INT(emit_rc, 0);
    ASSERT_STREQ(err, "");
    ASSERT_STR_CONTAINS(c_out,
                        "typedef struct ward_res_unit_i32_t {\n"
                        "    uint8_t tag;\n"
                        "    int32_t err;\n"
                        "} ward_res_unit_i32_t;");
    ASSERT_TRUE(write_all_file(c_path, c_out));

    /* 2. Compile emitted C11 strictly with -Wall -Wextra -Werror -fsanitize=address,undefined */
    const char *cc = getenv("CC");
    if (cc == NULL || cc[0] == '\0') {
        cc = "cc";
    }
    char cc_out[512];
    const char *argv_cc[] = {
        cc,
        "-std=c11",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fsanitize=address,undefined",
        "-fno-sanitize-recover=all",
        "-o",
        bin_path,
        c_path,
        NULL,
    };
    int cc_rc = run_process_capture(argv_cc, true, cc_out, sizeof(cc_out), err,
                                    sizeof(err));
    ASSERT_STREQ(err, "");
    ASSERT_EQ_INT(cc_rc, 0);

    /* 3. Execute sanitized binary and assert zero ASan/UBSan errors and exit 0 */
    char run_out[256];
    const char *argv_exec[] = {bin_path, NULL};
    int exec_rc = run_process_capture(argv_exec, false, run_out,
                                      sizeof(run_out), err, sizeof(err));
    ASSERT_STREQ(err, "");
    ASSERT_EQ_INT(exec_rc, 0);

    /* 4. Also verify direct `ward run` succeeds */
    const char *argv_ward_run[] = {get_ward_bin(), "run", wd_path, NULL};
    int ward_run_rc = run_process_capture(argv_ward_run, false, run_out,
                                          sizeof(run_out), err, sizeof(err));

    unlink(wd_path);
    unlink(c_path);
    unlink(bin_path);
    rmdir(dir);

    ASSERT_STREQ(err, "");
    ASSERT_EQ_INT(ward_run_rc, 0);
}

int main(void) {
    RUN_TEST(test_m2_e2e_deterministic_drops);
    RUN_TEST(test_m2_e2e_npo_and_c_ffi_getenv);
    RUN_TEST(test_m2_e2e_zst_result_strict_c11_and_sanitizers);
    return TEST_REPORT("m2_e2e");
}
