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

TEST(test_e2e_ascii_lexer_utf16_and_lifetimes_with_char_byte_literals) {
    char dir_tmpl[] = "/tmp/ward_e2e_char_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/main.wd", dir);

    const char *src =
        "fn count_classes<'a>(s: &'a str, out_utf16: &mut [u16]) -> i32 {\n"
        "    var letters: i32 = 0;\n"
        "    var digits: i32 = 0;\n"
        "    var ws: i32 = 0;\n"
        "    var i: usize = 0;\n"
        "    while i < s.len() {\n"
        "        let c: u8 = s[i];\n"
        "        if i < out_utf16.len() {\n"
        "            out_utf16[i] = c as u16;\n"
        "        }\n"
        "        if c >= b'a' && c <= b'z' {\n"
        "            letters = letters + 1;\n"
        "        } else if c >= b'0' && c <= b'9' {\n"
        "            digits = digits + 1;\n"
        "        } else {\n"
        "            match c {\n"
        "                b' ' | b'\\t' | b'\\n' => { ws = ws + 1; }\n"
        "                _ => {}\n"
        "            }\n"
        "        }\n"
        "        i = i + 1;\n"
        "    }\n"
        "    return letters * 10 + digits + ws;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    var utf16: [u16; 16] = [0; 16];\n"
        "    let score: i32 = count_classes(\"ab 12\\n\\t\", &mut utf16[..]);\n"
        "    let lambda_cp: u32 = '\xCE\xBB';\n"
        "    let ok_u16: bool = utf16[0] == 'a' && utf16[1] == 'b' &&\n"
        "                       utf16[5] == '\\n' && lambda_cp == 0x03BB;\n"
        "    if !ok_u16 {\n"
        "        return 1;\n"
        "    }\n"
        "    // letters=2 (20) + digits=2 + ws=3 (space, \\n, \\t) = 25\n"
        "    return score;\n"
        "}\n";
    ASSERT_TRUE(write_text(wd_path, src));

    char out[256];
    char err[2048];
    const char *argv[] = {get_ward_bin(), "run", wd_path, NULL};
    int rc = run_process_capture(argv, out, sizeof(out), err, sizeof(err));
    if (rc != 25) {
        fprintf(stderr, "ward run failed (rc=%d):\nstdout: %s\nstderr: %s\n",
                rc, out, err);
    }
    ASSERT_EQ_INT(rc, 25);

    unlink(wd_path);
    rmdir(dir);
}

TEST(test_e2e_floats_narrow_ints_ffi_struct_comptime_and_dyn_trait) {
    char dir_tmpl[] = "/tmp/ward_e2e_float_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/main.wd", dir);

    const char *src =
        "extern \"C\" struct Sample {\n"
        "    tag: i8,\n"
        "    delta: i16,\n"
        "    flags: u16,\n"
        "    gain: f32,\n"
        "    value: f64,\n"
        "}\n"
        "trait Scorer {\n"
        "    fn score(self: &Self) -> i32;\n"
        "}\n"
        "impl Scorer for f64 {\n"
        "    fn score(self: &Self) -> i32 {\n"
        "        return (*self * 2.0) as i32;\n"
        "    }\n"
        "}\n"
        "const SCALE: f32 = 1.5;\n"
        "static mut ACCUM: f64 = -0.5;\n"
        "fn eval_dyn(s: &dyn Scorer) -> i32 {\n"
        "    return s.score();\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    comptime {\n"
        "        comptime assert(i8.size() == 1, \"i8\");\n"
        "        comptime assert(i16.size() == 2, \"i16\");\n"
        "        comptime assert(u16.size() == 2, \"u16\");\n"
        "        comptime assert(f32.size() == 4, \"f32\");\n"
        "        comptime assert(f64.size() == 8, \"f64\");\n"
        "        comptime assert(Sample.is_c_abi(), \"Sample c_abi\");\n"
        "    }\n"
        "    let s = Sample {\n"
        "        tag: -10,\n"
        "        delta: -200,\n"
        "        flags: 0x0100,\n"
        "        gain: SCALE * 2.0,\n"
        "        value: 4.5,\n"
        "    };\n"
        "    let v: f64 = unsafe {\n"
        "        ACCUM = ACCUM + s.value + (s.gain as f64);\n"
        "        ACCUM\n"
        "    };\n"
        "    // ACCUM = -0.5 + 4.5 + 3.0 = 7.0; eval_dyn -> 14\n"
        "    let d: i32 = eval_dyn(&v);\n"
        "    // flags(256) + delta(-200) + tag(-10) = 46; 46 + 14 = 60\n"
        "    let narrow: i32 = (s.flags as i32) + (s.delta as i32) + (s.tag as i32);\n"
        "    return narrow + d;\n"
        "}\n";
    ASSERT_TRUE(write_text(wd_path, src));

    char out[256];
    char err[2048];
    const char *argv[] = {get_ward_bin(), "run", wd_path, NULL};
    int rc = run_process_capture(argv, out, sizeof(out), err, sizeof(err));
    if (rc != 60) {
        fprintf(stderr, "ward run failed (rc=%d):\nstdout: %s\nstderr: %s\n",
                rc, out, err);
    }
    ASSERT_EQ_INT(rc, 60);

    unlink(wd_path);
    rmdir(dir);
}

TEST(test_e2e_should_fail_invalid_primitives_and_literals) {
    char dir_tmpl[] = "/tmp/ward_e2e_prim_bad_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/bad.wd", dir);

    char out[256];
    char err[2048];

    /* 1. Out-of-range i8 literal -> E0304 */
    ASSERT_TRUE(write_text(wd_path, "fn main() { let _x: i8 = 128; }\n"));
    const char *argv1[] = {get_ward_bin(), "check", wd_path, NULL};
    int rc1 = run_process_capture(argv1, out, sizeof(out), err, sizeof(err));
    ASSERT_NE(rc1, 0);
    ASSERT_STR_CONTAINS(err, "E0304");

    /* 2. Non-ASCII byte literal -> E0103 */
    ASSERT_TRUE(
        write_text(wd_path, "fn main() { let _b: u8 = b'\xCE\xBB'; }\n"));
    int rc2 = run_process_capture(argv1, out, sizeof(out), err, sizeof(err));
    ASSERT_NE(rc2, 0);
    ASSERT_STR_CONTAINS(err, "E0103");

    /* 3. Float bitwise AND -> E0304 */
    ASSERT_TRUE(
        write_text(wd_path, "fn main() { let _f: f64 = 1.0 & 2.0; }\n"));
    int rc3 = run_process_capture(argv1, out, sizeof(out), err, sizeof(err));
    ASSERT_NE(rc3, 0);
    ASSERT_STR_CONTAINS(err, "E0304");

    unlink(wd_path);
    rmdir(dir);
}

int main(void) {
    RUN_TEST(test_e2e_ascii_lexer_utf16_and_lifetimes_with_char_byte_literals);
    RUN_TEST(test_e2e_floats_narrow_ints_ffi_struct_comptime_and_dyn_trait);
    RUN_TEST(test_e2e_should_fail_invalid_primitives_and_literals);
    return TEST_REPORT("primitives_literals_e2e");
}
