#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "test_harness.h"

#include <errno.h>
#include <limits.h>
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

static int run_cmd_in_dir(const char *cwd, const char *cc_flags,
                          const char *const *argv, char *out_buf,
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

        if (cwd != NULL && chdir(cwd) != 0) {
            _exit(126);
        }
        if (cc_flags != NULL) {
            setenv("WARD_CC_FLAGS", cc_flags, 1);
        } else {
            unsetenv("WARD_CC_FLAGS");
        }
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

static bool write_text(const char *path, const char *content) {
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

static void mk_dir(const char *path) { (void)mkdir(path, 0755); }

static bool exists_path(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static void get_abs_ward(char *buf, size_t size) {
    char resolved[PATH_MAX];
    if (realpath(WARD_BIN, resolved) != NULL) {
        (void)snprintf(buf, size, "%s", resolved);
    } else {
        (void)snprintf(buf, size, "%s", WARD_BIN);
    }
}

/* E2E Test 1 (Dynamic Dispatch):
 * Define `trait Formatter { fn format(self: &Self) -> i32; }`, implement it
 * for two distinct structs, pass both as `&dyn Formatter` to a single
 * non-generic function, and assert stdout + exit code via `ward run`. */
TEST(test_m5_e2e_dynamic_dispatch) {
    char ward_bin[PATH_MAX];
    get_abs_ward(ward_bin, sizeof(ward_bin));

    char dir_tmpl[] = "/tmp/ward_m5_dyn_XXXXXX";
    char *tmp_dir = mkdtemp(dir_tmpl);
    ASSERT_TRUE(tmp_dir != NULL);

    char wd_path[512];
    (void)snprintf(wd_path, sizeof(wd_path), "%s/dyn_dispatch.wd", tmp_dir);

    const char *src =
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "\n"
        "trait Formatter {\n"
        "    fn format(self: &Self) -> i32;\n"
        "}\n"
        "\n"
        "struct Metric {\n"
        "    value: i32,\n"
        "}\n"
        "\n"
        "struct Ratio {\n"
        "    num: i32,\n"
        "    den: i32,\n"
        "}\n"
        "\n"
        "impl Formatter for Metric {\n"
        "    fn format(self: &Self) -> i32 {\n"
        "        unsafe { puts(\"format:Metric\"); }\n"
        "        return self.value;\n"
        "    }\n"
        "}\n"
        "\n"
        "impl Formatter for Ratio {\n"
        "    fn format(self: &Self) -> i32 {\n"
        "        unsafe { puts(\"format:Ratio\"); }\n"
        "        return self.num / self.den;\n"
        "    }\n"
        "}\n"
        "\n"
        "fn emit_value(f: &dyn Formatter) -> i32 {\n"
        "    return f.format();\n"
        "}\n"
        "\n"
        "fn main() -> i32 {\n"
        "    let m: Metric = Metric { value: 30 };\n"
        "    let r: Ratio = Ratio { num: 36, den: 3 };\n"
        "    let a: i32 = emit_value(&m);\n"
        "    let b: i32 = emit_value(&r);\n"
        "    return a + b;\n" /* 30 + 12 = 42 */
        "}\n";

    ASSERT_TRUE(write_text(wd_path, src));

    const char *run_argv[] = {ward_bin, "run", wd_path, NULL};
    char out[2048];
    char err[2048];
    int rc = run_cmd_in_dir(NULL, NULL, run_argv, out, sizeof(out), err,
                            sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "dyn_dispatch failed (rc=%d)\nout:%s\nerr:%s\n", rc, out,
                err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(out,
                 "format:Metric\n"
                 "format:Ratio\n");

    (void)unlink(wd_path);
    (void)rmdir(tmp_dir);
}

/* E2E Test 2 (Multi-Scroll + `[c-dependencies]` + `ward check` + `ward clean`):
 * Workspace with:
 *  - `cwrapper/` local path scroll compiling vendored `csrc/safe_div.c` +
 *    `csrc/include/safe_div.h` via `[c-dependencies]` (with `-DWARD_SCALE=2`),
 *    exposing a safe `Result<i32, i32>` and `Option<i32>` Ward wrapper.
 *  - `app/` root scroll depending on `cwrapper = { path = "../cwrapper" }`.
 * Runs `ward check`, `ward build`, `ward run` under ASan/UBSan (`WARD_CC_FLAGS`),
 * verifies exit code 0 and output, then verifies `ward clean` removes `.ward/`. */
TEST(test_m5_e2e_multi_scroll_and_c_dependencies) {
    char ward_bin[PATH_MAX];
    get_abs_ward(ward_bin, sizeof(ward_bin));

    char ws_tmpl[] = "/tmp/ward_m5_ws_XXXXXX";
    char *ws_dir = mkdtemp(ws_tmpl);
    ASSERT_TRUE(ws_dir != NULL);

    char lib_dir[512], lib_src[544], lib_csrc[544], lib_cinc[576];
    char app_dir[512], app_src[544];
    (void)snprintf(lib_dir, sizeof(lib_dir), "%s/cwrapper", ws_dir);
    (void)snprintf(lib_src, sizeof(lib_src), "%s/src", lib_dir);
    (void)snprintf(lib_csrc, sizeof(lib_csrc), "%s/csrc", lib_dir);
    (void)snprintf(lib_cinc, sizeof(lib_cinc), "%s/include", lib_csrc);
    (void)snprintf(app_dir, sizeof(app_dir), "%s/app", ws_dir);
    (void)snprintf(app_src, sizeof(app_src), "%s/src", app_dir);

    mk_dir(lib_dir);
    mk_dir(lib_src);
    mk_dir(lib_csrc);
    mk_dir(lib_cinc);
    mk_dir(app_dir);
    mk_dir(app_src);

    char p[768];
    /* Vendored C header */
    (void)snprintf(p, sizeof(p), "%s/safe_div.h", lib_cinc);
    ASSERT_TRUE(write_text(
        p,
        "#ifndef SAFE_DIV_H\n"
        "#define SAFE_DIV_H\n"
        "#include <stdint.h>\n"
        "int32_t c_scaled_div(int32_t a, int32_t b, int32_t *out_q);\n"
        "#endif\n"));

    /* Vendored C source (uses include + define WARD_SCALE=2) */
    (void)snprintf(p, sizeof(p), "%s/safe_div.c", lib_csrc);
    ASSERT_TRUE(write_text(
        p,
        "#include \"safe_div.h\"\n"
        "#ifndef WARD_SCALE\n"
        "#define WARD_SCALE 1\n"
        "#endif\n"
        "int32_t c_scaled_div(int32_t a, int32_t b, int32_t *out_q) {\n"
        "    if (b == 0 || out_q == 0) {\n"
        "        return -1;\n"
        "    }\n"
        "    *out_q = (a / b) * WARD_SCALE;\n"
        "    return 0;\n"
        "}\n"));

    /* Local dependency scroll.toml */
    (void)snprintf(p, sizeof(p), "%s/scroll.toml", lib_dir);
    ASSERT_TRUE(write_text(
        p,
        "[scroll]\n"
        "name = \"cwrapper\"\n"
        "version = \"0.1.0\"\n"
        "\n"
        "[c-dependencies.safediv]\n"
        "sources = [\"csrc/safe_div.c\"]\n"
        "include = [\"csrc/include\"]\n"
        "defines = [\"WARD_SCALE=2\"]\n"));

    /* Safe Ward wrapper in cwrapper/src/lib.wd */
    (void)snprintf(p, sizeof(p), "%s/lib.wd", lib_src);
    ASSERT_TRUE(write_text(
        p,
        "extern \"C\" fn c_scaled_div(a: i32, b: i32, out_q: &mut i32) -> i32;\n"
        "\n"
        "pub fn safe_scaled_div(a: i32, b: i32) -> Result<i32, i32> {\n"
        "    var q: i32 = 0;\n"
        "    let rc: i32 = unsafe { c_scaled_div(a, b, &mut q) };\n"
        "    if rc != 0 {\n"
        "        return Err(rc);\n"
        "    }\n"
        "    return Ok(q);\n"
        "}\n"
        "\n"
        "pub fn checked_div_opt(a: i32, b: i32) -> Option<i32> {\n"
        "    return match safe_scaled_div(a, b) {\n"
        "        Ok(v) => Some(v),\n"
        "        Err(_) => None,\n"
        "    };\n"
        "}\n"));

    /* Root app scroll.toml */
    (void)snprintf(p, sizeof(p), "%s/scroll.toml", app_dir);
    ASSERT_TRUE(write_text(
        p,
        "[scroll]\n"
        "name = \"demo_app\"\n"
        "version = \"0.1.0\"\n"
        "\n"
        "[dependencies]\n"
        "cwrapper = { path = \"../cwrapper\" }\n"));

    /* Root app/src/main.wd */
    (void)snprintf(p, sizeof(p), "%s/main.wd", app_src);
    ASSERT_TRUE(write_text(
        p,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "use cwrapper::{safe_scaled_div, checked_div_opt};\n"
        "\n"
        "fn run_checks() -> Result<(), i32> {\n"
        "    let q: i32 = safe_scaled_div(42, 2)?;\n" /* (42/2)*2 = 42 */
        "    if q != 42 {\n"
        "        return Err(10);\n"
        "    }\n"
        "    if let Err(_) = safe_scaled_div(10, 0) {\n"
        "        unsafe { puts(\"div0 caught\"); }\n"
        "    } else {\n"
        "        return Err(11);\n"
        "    }\n"
        "    if let Some(v) = checked_div_opt(20, 4) {\n" /* (20/4)*2 = 10 */
        "        if v == 10 {\n"
        "            unsafe { puts(\"opt ok\"); }\n"
        "        } else {\n"
        "            return Err(12);\n"
        "        }\n"
        "    } else {\n"
        "        return Err(13);\n"
        "    }\n"
        "    return Ok(());\n"
        "}\n"
        "\n"
        "fn main() -> i32 {\n"
        "    return match run_checks() {\n"
        "        Ok(_) => 0,\n"
        "        Err(code) => code,\n"
        "    };\n"
        "}\n"));

    char out[2048];
    char err[2048];
    const char *san_flags =
        "-fsanitize=address,undefined -fno-sanitize-recover=all";

    /* 1. `ward check` (frontend + borrowck only, no .ward/ created) */
    const char *check_argv[] = {ward_bin, "check", NULL};
    int check_rc = run_cmd_in_dir(app_dir, NULL, check_argv, out, sizeof(out),
                                  err, sizeof(err));
    if (check_rc != 0) {
        fprintf(stderr, "ward check failed:\n%s\n", err);
    }
    ASSERT_EQ_INT(check_rc, 0);

    char ward_build_bin[640];
    (void)snprintf(ward_build_bin, sizeof(ward_build_bin),
                   "%s/.ward/build/demo_app", app_dir);
    ASSERT_FALSE(exists_path(ward_build_bin));

    /* 2. `ward build` (compiles vendored C + Ward into .ward/build/demo_app) */
    const char *build_argv[] = {ward_bin, "build", NULL};
    int build_rc = run_cmd_in_dir(app_dir, san_flags, build_argv, out,
                                  sizeof(out), err, sizeof(err));
    if (build_rc != 0) {
        fprintf(stderr, "ward build failed:\n%s\n", err);
    }
    ASSERT_EQ_INT(build_rc, 0);
    ASSERT_TRUE(exists_path(ward_build_bin));

    /* 3. `ward run` under ASan/UBSan -> exit code 0 */
    const char *run_argv[] = {ward_bin, "run", NULL};
    int run_rc = run_cmd_in_dir(app_dir, san_flags, run_argv, out, sizeof(out),
                                err, sizeof(err));
    if (run_rc != 0) {
        fprintf(stderr, "ward run failed (rc=%d)\nout:%s\nerr:%s\n", run_rc,
                out, err);
    }
    ASSERT_EQ_INT(run_rc, 0);
    ASSERT_STREQ(out,
                 "div0 caught\n"
                 "opt ok\n");
    ASSERT_STREQ(err, "");

    /* 4. `ward clean` wipes `.ward/` */
    const char *clean_argv[] = {ward_bin, "clean", NULL};
    int clean_rc = run_cmd_in_dir(app_dir, NULL, clean_argv, out, sizeof(out),
                                  err, sizeof(err));
    ASSERT_EQ_INT(clean_rc, 0);
    char dot_ward[600];
    (void)snprintf(dot_ward, sizeof(dot_ward), "%s/.ward", app_dir);
    ASSERT_FALSE(exists_path(dot_ward));

    /* Cleanup temp workspace */
    (void)snprintf(p, sizeof(p), "%s/main.wd", app_src);
    (void)unlink(p);
    (void)snprintf(p, sizeof(p), "%s/scroll.toml", app_dir);
    (void)unlink(p);
    (void)rmdir(app_src);
    (void)rmdir(app_dir);

    (void)snprintf(p, sizeof(p), "%s/safe_div.h", lib_cinc);
    (void)unlink(p);
    (void)snprintf(p, sizeof(p), "%s/safe_div.c", lib_csrc);
    (void)unlink(p);
    (void)snprintf(p, sizeof(p), "%s/lib.wd", lib_src);
    (void)unlink(p);
    (void)snprintf(p, sizeof(p), "%s/scroll.toml", lib_dir);
    (void)unlink(p);
    (void)rmdir(lib_cinc);
    (void)rmdir(lib_csrc);
    (void)rmdir(lib_src);
    (void)rmdir(lib_dir);
    (void)rmdir(ws_dir);
}

/* E2E Test 3 (Comptime Features):
 * Verify `comptime if config.feature("fast")` switches code paths cleanly
 * based on `scroll.toml` (including pruning invalid code in the untaken branch). */
TEST(test_m5_e2e_comptime_features_from_scroll_toml) {
    char ward_bin[PATH_MAX];
    get_abs_ward(ward_bin, sizeof(ward_bin));

    char dir_tmpl[] = "/tmp/ward_m5_feat_XXXXXX";
    char *app_dir = mkdtemp(dir_tmpl);
    ASSERT_TRUE(app_dir != NULL);

    char src_dir[544];
    (void)snprintf(src_dir, sizeof(src_dir), "%s/src", app_dir);
    mk_dir(src_dir);

    char toml_path[600];
    char main_path[600];
    (void)snprintf(toml_path, sizeof(toml_path), "%s/scroll.toml", app_dir);
    (void)snprintf(main_path, sizeof(main_path), "%s/main.wd", src_dir);

    ASSERT_TRUE(write_text(
        main_path,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "\n"
        "fn main() -> i32 {\n"
        "    comptime if config.feature(\"fast\") {\n"
        "        unsafe { puts(\"mode:fast\"); }\n"
        "        return 42;\n"
        "    } else {\n"
        "        unsafe { puts(\"mode:slow\"); }\n"
        "        return 7;\n"
        "    }\n"
        "}\n"));

    char out[1024];
    char err[1024];
    const char *run_argv[] = {ward_bin, "run", NULL};
    const char *clean_argv[] = {ward_bin, "clean", NULL};

    /* 1. fast = true -> prints "mode:fast" and exits 42 */
    ASSERT_TRUE(write_text(toml_path,
                           "[scroll]\n"
                           "name = \"feat_demo\"\n"
                           "[features]\n"
                           "fast = true\n"));
    int rc_fast = run_cmd_in_dir(app_dir, NULL, run_argv, out, sizeof(out), err,
                                 sizeof(err));
    ASSERT_EQ_INT(rc_fast, 42);
    ASSERT_STREQ(out, "mode:fast\n");

    /* 2. fast = false -> prints "mode:slow" and exits 7 */
    ASSERT_TRUE(write_text(toml_path,
                           "[scroll]\n"
                           "name = \"feat_demo\"\n"
                           "[features]\n"
                           "fast = false\n"));
    int rc_slow = run_cmd_in_dir(app_dir, NULL, run_argv, out, sizeof(out), err,
                                 sizeof(err));
    ASSERT_EQ_INT(rc_slow, 7);
    ASSERT_STREQ(out, "mode:slow\n");

    (void)run_cmd_in_dir(app_dir, NULL, clean_argv, out, sizeof(out), err,
                         sizeof(err));
    (void)unlink(main_path);
    (void)unlink(toml_path);
    (void)rmdir(src_dir);
    (void)rmdir(app_dir);
}

TEST(test_m5_e2e_comptime_target_platform_queries) {
    char ward_bin[PATH_MAX];
    get_abs_ward(ward_bin, sizeof(ward_bin));

    char dir_tmpl[] = "/tmp/ward_m5_tgt_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_TRUE(dir != NULL);

    char wd_path[600];
    (void)snprintf(wd_path, sizeof(wd_path), "%s/target_info.wd", dir);

    ASSERT_TRUE(write_text(
        wd_path,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "\n"
        "fn main() -> i32 {\n"
        "    let os: *const u8 = config.target_os();\n"
        "    let _ = unsafe { puts(os) };\n"
        "    comptime if config.target_os() == \"windows\" {\n"
        "        // Pruned on POSIX hosts\n"
        "        return win32_only_undefined_call();\n"
        "    } else comptime if config.target_os() == \"linux\" ||\n"
        "                       config.target_os() == \"macos\" ||\n"
        "                       config.target_os() == \"freebsd\" {\n"
        "        let bits: usize = config.target_ptr_width();\n"
        "        let expected_bits: usize = comptime { usize.size() * 8 };\n"
        "        let arch: &str = config.target_arch();\n"
        "        if bits == expected_bits && arch.len() > 0 {\n"
        "            return 42;\n"
        "        }\n"
        "        return 1;\n"
        "    } else {\n"
        "        return 2;\n"
        "    }\n"
        "}\n"));

    char out[512];
    char err[1024];
    const char *run_argv[] = {ward_bin, "run", wd_path, NULL};
    int rc = run_cmd_in_dir(dir, NULL, run_argv, out, sizeof(out), err,
                            sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "target query run failed (rc=%d):\nout:%s\nerr:%s\n",
                rc, out, err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(err, "");
#if defined(__linux__)
    ASSERT_STREQ(out, "linux\n");
#elif defined(__APPLE__)
    ASSERT_STREQ(out, "macos\n");
#elif defined(__FreeBSD__)
    ASSERT_STREQ(out, "freebsd\n");
#endif

    (void)unlink(wd_path);
    (void)rmdir(dir);
}

int main(void) {
    RUN_TEST(test_m5_e2e_dynamic_dispatch);
    RUN_TEST(test_m5_e2e_multi_scroll_and_c_dependencies);
    RUN_TEST(test_m5_e2e_comptime_features_from_scroll_toml);
    RUN_TEST(test_m5_e2e_comptime_target_platform_queries);
    return TEST_REPORT("m5_e2e");
}
