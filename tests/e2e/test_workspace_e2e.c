#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "test_harness.h"
#include "ward/platform.h"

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
    const char *env = getenv("WARD_BIN");
    const char *bin = (env != NULL && env[0] != '\0') ? env : WARD_BIN;
    char resolved[PATH_MAX];
    if (ward_plat_realpath(bin, resolved, sizeof(resolved))) {
        (void)snprintf(buf, size, "%s", resolved);
    } else {
        (void)snprintf(buf, size, "%s", bin);
    }
}

/* E2E Test 1: Virtual workspace with library member (with [c-dependencies])
 * and binary member depending on it. Verifies check, build, run, -p --emit,
 * shared .ward/build when building from member dir, and clean. */
TEST(test_e2e_virtual_workspace_check_build_run_clean) {
    char ward_bin[PATH_MAX];
    get_abs_ward(ward_bin, sizeof(ward_bin));

    char ws_tmpl[] = "/tmp/ward_ws_virt_XXXXXX";
    char *ws_dir = mkdtemp(ws_tmpl);
    ASSERT_NOT_NULL(ws_dir);

    char lib_dir[512], lib_src[544], lib_csrc[544];
    char app_dir[512], app_src[544];
    (void)snprintf(lib_dir, sizeof(lib_dir), "%s/lib_math", ws_dir);
    (void)snprintf(lib_src, sizeof(lib_src), "%s/src", lib_dir);
    (void)snprintf(lib_csrc, sizeof(lib_csrc), "%s/csrc", lib_dir);
    (void)snprintf(app_dir, sizeof(app_dir), "%s/app_calc", ws_dir);
    (void)snprintf(app_src, sizeof(app_src), "%s/src", app_dir);

    mk_dir(lib_dir);
    mk_dir(lib_src);
    mk_dir(lib_csrc);
    mk_dir(app_dir);
    mk_dir(app_src);

    char p[768];
    /* Virtual workspace root scroll.toml */
    (void)snprintf(p, sizeof(p), "%s/scroll.toml", ws_dir);
    ASSERT_TRUE(write_text(
        p,
        "[workspace]\n"
        "members = [\"lib_math\", \"app_calc\"]\n"));

    /* C helper inside lib_math */
    (void)snprintf(p, sizeof(p), "%s/add_c.c", lib_csrc);
    ASSERT_TRUE(write_text(
        p,
        "#include <stdint.h>\n"
        "int32_t ws_c_add(int32_t a, int32_t b) { return a + b; }\n"));

    /* lib_math/scroll.toml */
    (void)snprintf(p, sizeof(p), "%s/scroll.toml", lib_dir);
    ASSERT_TRUE(write_text(
        p,
        "[scroll]\n"
        "name = \"lib_math\"\n"
        "version = \"0.1.0\"\n"
        "\n"
        "[c-dependencies]\n"
        "sources = [\"csrc/add_c.c\"]\n"));

    /* lib_math/src/lib.wd (no fn main) */
    (void)snprintf(p, sizeof(p), "%s/lib.wd", lib_src);
    ASSERT_TRUE(write_text(
        p,
        "extern \"C\" fn ws_c_add(a: i32, b: i32) -> i32;\n"
        "\n"
        "pub fn add_twice(x: i32, y: i32) -> i32 {\n"
        "    return unsafe { ws_c_add(x, y) } * 2;\n"
        "}\n"));

    /* app_calc/scroll.toml */
    (void)snprintf(p, sizeof(p), "%s/scroll.toml", app_dir);
    ASSERT_TRUE(write_text(
        p,
        "[scroll]\n"
        "name = \"app_calc\"\n"
        "version = \"0.1.0\"\n"
        "\n"
        "[dependencies]\n"
        "lib_math = { path = \"../lib_math\" }\n"));

    /* app_calc/src/main.wd */
    (void)snprintf(p, sizeof(p), "%s/main.wd", app_src);
    ASSERT_TRUE(write_text(
        p,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "use lib_math::add_twice;\n"
        "\n"
        "fn main() -> i32 {\n"
        "    unsafe { puts(\"ws ok\"); }\n"
        "    return add_twice(10, 11);\n" /* (10 + 11) * 2 = 42 */
        "}\n"));

    char out[4096];
    char err[2048];
    const char *san_flags =
        "-fsanitize=address,undefined -fno-sanitize-recover=all";

    /* 1. `ward check` from workspace root */
    const char *check_argv[] = {ward_bin, "check", NULL};
    int check_rc = run_cmd_in_dir(ws_dir, NULL, check_argv, out, sizeof(out),
                                  err, sizeof(err));
    if (check_rc != 0) {
        fprintf(stderr, "workspace check failed:\n%s\n", err);
    }
    ASSERT_EQ_INT(check_rc, 0);

    char ws_dot_ward[600];
    (void)snprintf(ws_dot_ward, sizeof(ws_dot_ward), "%s/.ward", ws_dir);
    ASSERT_FALSE(exists_path(ws_dot_ward));

    /* 2. `ward build` from workspace root builds both members into <ws>/.ward/build/ */
    const char *build_argv[] = {ward_bin, "build", NULL};
    int build_rc = run_cmd_in_dir(ws_dir, san_flags, build_argv, out,
                                  sizeof(out), err, sizeof(err));
    if (build_rc != 0) {
        fprintf(stderr, "workspace build failed:\n%s\n", err);
    }
    ASSERT_EQ_INT(build_rc, 0);

    char lib_obj[640], app_bin[640];
    (void)snprintf(lib_obj, sizeof(lib_obj), "%s/.ward/build/lib_math.o",
                   ws_dir);
    (void)snprintf(app_bin, sizeof(app_bin), "%s/.ward/build/app_calc%s",
                   ws_dir, WARD_EXE_SUFFIX);
    ASSERT_TRUE(exists_path(lib_obj));
    ASSERT_TRUE(exists_path(app_bin));

    /* 3. `ward run` from workspace root runs the sole binary member */
    const char *run_argv[] = {ward_bin, "run", NULL};
    int run_rc = run_cmd_in_dir(ws_dir, san_flags, run_argv, out, sizeof(out),
                                err, sizeof(err));
    if (run_rc != 42) {
        fprintf(stderr, "workspace run failed (rc=%d):\nout:%s\nerr:%s\n",
                run_rc, out, err);
    }
    ASSERT_EQ_INT(run_rc, 42);
    ASSERT_STREQ(out, "ws ok\n");
    ASSERT_STREQ(err, "");

    /* 4. `ward build -p app_calc --emit=c` emits C for the selected member */
    const char *emit_argv[] = {ward_bin, "build", "-p", "app_calc", "--emit=c",
                               NULL};
    int emit_rc = run_cmd_in_dir(ws_dir, NULL, emit_argv, out, sizeof(out), err,
                                 sizeof(err));
    ASSERT_EQ_INT(emit_rc, 0);
    ASSERT_STR_CONTAINS(out, "int main(int argc, char **argv)");

    /* 5. `ward clean` removes <ws>/.ward/ */
    const char *clean_argv[] = {ward_bin, "clean", NULL};
    int clean_rc = run_cmd_in_dir(ws_dir, NULL, clean_argv, out, sizeof(out),
                                  err, sizeof(err));
    ASSERT_EQ_INT(clean_rc, 0);
    ASSERT_FALSE(exists_path(ws_dot_ward));

    /* 6. Building from inside a member dir writes into the enclosing workspace's .ward/build */
    int mem_build_rc = run_cmd_in_dir(app_dir, san_flags, build_argv, out,
                                      sizeof(out), err, sizeof(err));
    ASSERT_EQ_INT(mem_build_rc, 0);
    ASSERT_TRUE(exists_path(app_bin));

    char app_dot_ward[600];
    (void)snprintf(app_dot_ward, sizeof(app_dot_ward), "%s/.ward", app_dir);
    ASSERT_FALSE(exists_path(app_dot_ward));

    (void)ward_plat_rm_rf(ws_dir);
}

/* E2E Test 2: Workspace with multiple runnable binaries + `-p`/`--package` selection */
TEST(test_e2e_workspace_multiple_binaries_and_package_selection) {
    char ward_bin[PATH_MAX];
    get_abs_ward(ward_bin, sizeof(ward_bin));

    char ws_tmpl[] = "/tmp/ward_ws_multi_XXXXXX";
    char *ws_dir = mkdtemp(ws_tmpl);
    ASSERT_NOT_NULL(ws_dir);

    char a_dir[512], a_src[544], b_dir[512], b_src[544];
    (void)snprintf(a_dir, sizeof(a_dir), "%s/app_one", ws_dir);
    (void)snprintf(a_src, sizeof(a_src), "%s/src", a_dir);
    (void)snprintf(b_dir, sizeof(b_dir), "%s/app_two", ws_dir);
    (void)snprintf(b_src, sizeof(b_src), "%s/src", b_dir);
    mk_dir(a_dir);
    mk_dir(a_src);
    mk_dir(b_dir);
    mk_dir(b_src);

    char p[768];
    (void)snprintf(p, sizeof(p), "%s/scroll.toml", ws_dir);
    ASSERT_TRUE(write_text(p,
                           "[workspace]\n"
                           "members = [\"app_one\", \"app_two\"]\n"));

    (void)snprintf(p, sizeof(p), "%s/scroll.toml", a_dir);
    ASSERT_TRUE(write_text(p, "[scroll]\nname = \"app_one\"\n"));
    (void)snprintf(p, sizeof(p), "%s/main.wd", a_src);
    ASSERT_TRUE(write_text(p, "fn main() -> i32 { return 11; }\n"));

    (void)snprintf(p, sizeof(p), "%s/scroll.toml", b_dir);
    ASSERT_TRUE(write_text(p, "[scroll]\nname = \"app_two\"\n"));
    (void)snprintf(p, sizeof(p), "%s/main.wd", b_src);
    ASSERT_TRUE(write_text(p, "fn main() -> i32 { return 22; }\n"));

    char out[1024];
    char err[1024];

    /* `ward build` builds both binaries */
    const char *build_argv[] = {ward_bin, "build", NULL};
    ASSERT_EQ_INT(run_cmd_in_dir(ws_dir, NULL, build_argv, out, sizeof(out),
                                 err, sizeof(err)),
                  0);
    char bin_a[640], bin_b[640];
    (void)snprintf(bin_a, sizeof(bin_a), "%s/.ward/build/app_one%s", ws_dir,
                   WARD_EXE_SUFFIX);
    (void)snprintf(bin_b, sizeof(bin_b), "%s/.ward/build/app_two%s", ws_dir,
                   WARD_EXE_SUFFIX);
    ASSERT_TRUE(exists_path(bin_a));
    ASSERT_TRUE(exists_path(bin_b));

    /* `ward run` without -p fails because multiple runnable members exist */
    const char *run_ambig[] = {ward_bin, "run", NULL};
    ASSERT_NE(run_cmd_in_dir(ws_dir, NULL, run_ambig, out, sizeof(out), err,
                             sizeof(err)),
              0);
    ASSERT_STR_CONTAINS(err, "multiple runnable");

    /* `ward run -p app_one` exits 11 */
    const char *run_a[] = {ward_bin, "run", "-p", "app_one", NULL};
    ASSERT_EQ_INT(run_cmd_in_dir(ws_dir, NULL, run_a, out, sizeof(out), err,
                                 sizeof(err)),
                  11);

    /* `ward run --package=app_two` exits 22 */
    const char *run_b[] = {ward_bin, "run", "--package=app_two", NULL};
    ASSERT_EQ_INT(run_cmd_in_dir(ws_dir, NULL, run_b, out, sizeof(out), err,
                                 sizeof(err)),
                  22);

    /* Unknown member fails cleanly */
    const char *run_missing[] = {ward_bin, "run", "-p", "nope", NULL};
    ASSERT_NE(run_cmd_in_dir(ws_dir, NULL, run_missing, out, sizeof(out), err,
                             sizeof(err)),
              0);
    ASSERT_STR_CONTAINS(err, "not found");

    (void)ward_plat_rm_rf(ws_dir);
}

/* E2E Test 3: Hybrid manifest with both [scroll] and [workspace] */
TEST(test_e2e_hybrid_workspace_with_root_scroll) {
    char ward_bin[PATH_MAX];
    get_abs_ward(ward_bin, sizeof(ward_bin));

    char ws_tmpl[] = "/tmp/ward_ws_hybrid_XXXXXX";
    char *ws_dir = mkdtemp(ws_tmpl);
    ASSERT_NOT_NULL(ws_dir);

    char root_src[544], sub_dir[512], sub_src[544];
    (void)snprintf(root_src, sizeof(root_src), "%s/src", ws_dir);
    (void)snprintf(sub_dir, sizeof(sub_dir), "%s/helper", ws_dir);
    (void)snprintf(sub_src, sizeof(sub_src), "%s/src", sub_dir);
    mk_dir(root_src);
    mk_dir(sub_dir);
    mk_dir(sub_src);

    char p[768];
    (void)snprintf(p, sizeof(p), "%s/scroll.toml", ws_dir);
    ASSERT_TRUE(write_text(
        p,
        "[scroll]\n"
        "name = \"root_app\"\n"
        "\n"
        "[dependencies]\n"
        "helper = { path = \"helper\" }\n"
        "\n"
        "[workspace]\n"
        "members = [\"helper\"]\n"));

    (void)snprintf(p, sizeof(p), "%s/main.wd", root_src);
    ASSERT_TRUE(write_text(
        p,
        "use helper::answer;\n"
        "fn main() -> i32 { return answer(); }\n"));

    (void)snprintf(p, sizeof(p), "%s/scroll.toml", sub_dir);
    ASSERT_TRUE(write_text(p, "[scroll]\nname = \"helper\"\n"));
    (void)snprintf(p, sizeof(p), "%s/lib.wd", sub_src);
    ASSERT_TRUE(write_text(p, "pub fn answer() -> i32 { return 42; }\n"));

    char out[1024];
    char err[1024];
    const char *check_argv[] = {ward_bin, "check", NULL};
    ASSERT_EQ_INT(run_cmd_in_dir(ws_dir, NULL, check_argv, out, sizeof(out),
                                 err, sizeof(err)),
                  0);

    const char *run_argv[] = {ward_bin, "run", NULL};
    ASSERT_EQ_INT(run_cmd_in_dir(ws_dir, NULL, run_argv, out, sizeof(out), err,
                                 sizeof(err)),
                  42);

    (void)ward_plat_rm_rf(ws_dir);
}

/* E2E Test 4: Workspace error cases (missing member, duplicate member,
 * failing member check, library-only workspace run) */
TEST(test_e2e_workspace_error_cases) {
    char ward_bin[PATH_MAX];
    get_abs_ward(ward_bin, sizeof(ward_bin));

    char out[1024];
    char err[2048];

    /* 1. Missing member scroll.toml */
    {
        char ws_tmpl[] = "/tmp/ward_ws_err1_XXXXXX";
        char *ws_dir = mkdtemp(ws_tmpl);
        ASSERT_NOT_NULL(ws_dir);
        char p[768];
        (void)snprintf(p, sizeof(p), "%s/scroll.toml", ws_dir);
        ASSERT_TRUE(write_text(p, "[workspace]\nmembers = [\"does_not_exist\"]\n"));

        const char *argv[] = {ward_bin, "check", NULL};
        ASSERT_NE(run_cmd_in_dir(ws_dir, NULL, argv, out, sizeof(out), err,
                                 sizeof(err)),
                  0);
        ASSERT_STR_CONTAINS(err, "E0602");
        (void)ward_plat_rm_rf(ws_dir);
    }

    /* 2. Duplicate member in workspace */
    {
        char ws_tmpl[] = "/tmp/ward_ws_err2_XXXXXX";
        char *ws_dir = mkdtemp(ws_tmpl);
        ASSERT_NOT_NULL(ws_dir);
        char a_dir[512], a_src[544];
        (void)snprintf(a_dir, sizeof(a_dir), "%s/a", ws_dir);
        (void)snprintf(a_src, sizeof(a_src), "%s/src", a_dir);
        mk_dir(a_dir);
        mk_dir(a_src);

        char p[768];
        (void)snprintf(p, sizeof(p), "%s/scroll.toml", ws_dir);
        ASSERT_TRUE(write_text(p, "[workspace]\nmembers = [\"a\", \"./a\"]\n"));
        (void)snprintf(p, sizeof(p), "%s/scroll.toml", a_dir);
        ASSERT_TRUE(write_text(p, "[scroll]\nname = \"a\"\n"));
        (void)snprintf(p, sizeof(p), "%s/lib.wd", a_src);
        ASSERT_TRUE(write_text(p, "fn f() -> i32 { return 1; }\n"));

        const char *argv[] = {ward_bin, "check", NULL};
        ASSERT_NE(run_cmd_in_dir(ws_dir, NULL, argv, out, sizeof(out), err,
                                 sizeof(err)),
                  0);
        ASSERT_STR_CONTAINS(err, "E0602");
        (void)ward_plat_rm_rf(ws_dir);
    }

    /* 3. Type error in second member fails workspace check; library-only run fails */
    {
        char ws_tmpl[] = "/tmp/ward_ws_err3_XXXXXX";
        char *ws_dir = mkdtemp(ws_tmpl);
        ASSERT_NOT_NULL(ws_dir);
        char a_dir[512], a_src[544], b_dir[512], b_src[544];
        (void)snprintf(a_dir, sizeof(a_dir), "%s/a", ws_dir);
        (void)snprintf(a_src, sizeof(a_src), "%s/src", a_dir);
        (void)snprintf(b_dir, sizeof(b_dir), "%s/b", ws_dir);
        (void)snprintf(b_src, sizeof(b_src), "%s/src", b_dir);
        mk_dir(a_dir);
        mk_dir(a_src);
        mk_dir(b_dir);
        mk_dir(b_src);

        char p[768];
        (void)snprintf(p, sizeof(p), "%s/scroll.toml", ws_dir);
        ASSERT_TRUE(write_text(p, "[workspace]\nmembers = [\"a\", \"b\"]\n"));
        (void)snprintf(p, sizeof(p), "%s/scroll.toml", a_dir);
        ASSERT_TRUE(write_text(p, "[scroll]\nname = \"a\"\n"));
        (void)snprintf(p, sizeof(p), "%s/lib.wd", a_src);
        ASSERT_TRUE(write_text(p, "fn ok() -> i32 { return 1; }\n"));

        (void)snprintf(p, sizeof(p), "%s/scroll.toml", b_dir);
        ASSERT_TRUE(write_text(p, "[scroll]\nname = \"b\"\n"));
        (void)snprintf(p, sizeof(p), "%s/lib.wd", b_src);
        ASSERT_TRUE(write_text(p, "fn bad() -> i32 { return true; }\n"));

        const char *check_argv[] = {ward_bin, "check", NULL};
        ASSERT_NE(run_cmd_in_dir(ws_dir, NULL, check_argv, out, sizeof(out),
                                 err, sizeof(err)),
                  0);
        ASSERT_STR_CONTAINS(err, "E0304");

        /* Fix b so both are valid libraries, then `ward run` must fail cleanly */
        ASSERT_TRUE(write_text(p, "fn ok2() -> i32 { return 2; }\n"));
        ASSERT_EQ_INT(run_cmd_in_dir(ws_dir, NULL, check_argv, out, sizeof(out),
                                     err, sizeof(err)),
                      0);
        const char *run_argv[] = {ward_bin, "run", NULL};
        ASSERT_NE(run_cmd_in_dir(ws_dir, NULL, run_argv, out, sizeof(out), err,
                                 sizeof(err)),
                  0);
        ASSERT_STR_CONTAINS(err, "no runnable");

        (void)ward_plat_rm_rf(ws_dir);
    }
}

/* E2E Test 5: Cross-scroll `use <dep>::<item>;`, submodules, same-name
 * isolation across two dependencies, and `E0311` private item rejection. */
TEST(test_e2e_cross_scroll_use_and_visibility) {
    char ward_bin[PATH_MAX];
    get_abs_ward(ward_bin, sizeof(ward_bin));

    char ws_tmpl[] = "/tmp/ward_ws_use_XXXXXX";
    char *ws_dir = mkdtemp(ws_tmpl);
    ASSERT_NOT_NULL(ws_dir);

    char la_dir[512], la_src[544], lb_dir[512], lb_src[544], app_dir[512],
        app_src[544];
    (void)snprintf(la_dir, sizeof(la_dir), "%s/lib_a", ws_dir);
    (void)snprintf(la_src, sizeof(la_src), "%s/src", la_dir);
    (void)snprintf(lb_dir, sizeof(lb_dir), "%s/lib_b", ws_dir);
    (void)snprintf(lb_src, sizeof(lb_src), "%s/src", lb_dir);
    (void)snprintf(app_dir, sizeof(app_dir), "%s/app", ws_dir);
    (void)snprintf(app_src, sizeof(app_src), "%s/src", app_dir);
    mk_dir(la_dir);
    mk_dir(la_src);
    mk_dir(lb_dir);
    mk_dir(lb_src);
    mk_dir(app_dir);
    mk_dir(app_src);

    char p[768];
    (void)snprintf(p, sizeof(p), "%s/scroll.toml", ws_dir);
    ASSERT_TRUE(write_text(
        p,
        "[workspace]\n"
        "members = [\"lib_a\", \"lib_b\", \"app\"]\n"));

    /* lib_a */
    (void)snprintf(p, sizeof(p), "%s/scroll.toml", la_dir);
    ASSERT_TRUE(write_text(p, "[scroll]\nname = \"lib_a\"\n"));
    (void)snprintf(p, sizeof(p), "%s/extra.wd", la_src);
    ASSERT_TRUE(write_text(
        p, "pub fn bonus() -> i32 { return scroll::BASE; }\n"));
    (void)snprintf(p, sizeof(p), "%s/lib.wd", la_src);
    ASSERT_TRUE(write_text(
        p,
        "pub mod extra;\n"
        "pub const BASE: i32 = 10;\n"
        "fn hidden() -> i32 { return 99; }\n"
        "pub fn calc(x: i32) -> i32 { return x + 2; }\n"
        "pub struct Secret { inner: i32 }\n"
        "impl Secret {\n"
        "    pub fn new(v: i32) -> Secret { return Secret { inner: v }; }\n"
        "    pub fn get(&self) -> i32 { return self.inner; }\n"
        "}\n"));

    /* lib_b (also defines `pub fn calc` — must not collide with lib_a::calc!) */
    (void)snprintf(p, sizeof(p), "%s/scroll.toml", lb_dir);
    ASSERT_TRUE(write_text(p, "[scroll]\nname = \"lib_b\"\n"));
    (void)snprintf(p, sizeof(p), "%s/lib.wd", lb_src);
    ASSERT_TRUE(write_text(
        p, "pub fn calc(x: i32) -> i32 { return x * 3; }\n"));

    /* app depends on both lib_a and lib_b */
    (void)snprintf(p, sizeof(p), "%s/scroll.toml", app_dir);
    ASSERT_TRUE(write_text(
        p,
        "[scroll]\n"
        "name = \"app\"\n"
        "[dependencies]\n"
        "lib_a = { path = \"../lib_a\" }\n"
        "lib_b = { path = \"../lib_b\" }\n"));

    char main_p[768];
    (void)snprintf(main_p, sizeof(main_p), "%s/main.wd", app_src);
    ASSERT_TRUE(write_text(
        main_p,
        "use lib_a::{calc, Secret};\n"
        "use lib_a::extra::bonus;\n"
        "fn main() -> i32 {\n"
        "    let s: Secret = Secret::new(10);\n"
        "    return calc(s.get()) + bonus() + lib_b::calc(6) + 2;\n"
        "}\n")); /* (10+2) + 10 + (6*3) + 2 = 12 + 10 + 18 + 2 = 42 */

    char out[1024];
    char err[2048];
    const char *run_argv[] = {ward_bin, "run", NULL};
    int rc = run_cmd_in_dir(ws_dir, NULL, run_argv, out, sizeof(out), err,
                            sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "cross-scroll use failed (rc=%d):\nout:%s\nerr:%s\n",
                rc, out, err);
    }
    ASSERT_EQ_INT(rc, 42);

    /* Private item from dependency scroll must fail E0311 */
    ASSERT_TRUE(write_text(
        main_p,
        "use lib_a::hidden;\n"
        "fn main() -> i32 { return hidden(); }\n"));
    const char *check_argv[] = {ward_bin, "check", "-p", "app", NULL};
    ASSERT_NE(run_cmd_in_dir(ws_dir, NULL, check_argv, out, sizeof(out), err,
                             sizeof(err)),
              0);
    ASSERT_STR_CONTAINS(err, "E0311");

    /* Private struct field from dependency scroll must fail E0311 */
    ASSERT_TRUE(write_text(
        main_p,
        "use lib_a::Secret;\n"
        "fn main() -> i32 {\n"
        "    let s: Secret = Secret::new(5);\n"
        "    return s.inner;\n"
        "}\n"));
    ASSERT_NE(run_cmd_in_dir(ws_dir, NULL, check_argv, out, sizeof(out), err,
                             sizeof(err)),
              0);
    ASSERT_STR_CONTAINS(err, "E0311");

    (void)ward_plat_rm_rf(ws_dir);
}

/* E2E Test 6 (WARD-02 & WARD-03): Path traversal defense for [scroll] name
 * and [workspace] members (including `ward clean` and symlink escapes). */
TEST(test_e2e_manifest_path_traversal_defense) {
    char ward_bin[PATH_MAX];
    get_abs_ward(ward_bin, sizeof(ward_bin));

    char root_tmpl[] = "/tmp/ward_sec_trav_XXXXXX";
    char *root_dir = mkdtemp(root_tmpl);
    ASSERT_NOT_NULL(root_dir);

    char out[1024];
    char err[2048];

    /* 1. WARD-02: `[scroll] name` with `../` must fail without writing outside */
    {
        char victim_dir[512], proj_dir[512], proj_src[544];
        (void)snprintf(victim_dir, sizeof(victim_dir), "%s/victim", root_dir);
        (void)snprintf(proj_dir, sizeof(proj_dir), "%s/proj", root_dir);
        (void)snprintf(proj_src, sizeof(proj_src), "%s/src", proj_dir);
        mk_dir(victim_dir);
        mk_dir(proj_dir);
        mk_dir(proj_src);

        char p[768];
        (void)snprintf(p, sizeof(p), "%s/scroll.toml", proj_dir);
        ASSERT_TRUE(write_text(
            p,
            "[scroll]\n"
            "name = \"../../../victim/pwned\"\n"
            "version = \"0.1.0\"\n"));
        (void)snprintf(p, sizeof(p), "%s/main.wd", proj_src);
        ASSERT_TRUE(write_text(p, "fn main() -> i32 { return 0; }\n"));

        const char *build_argv[] = {ward_bin, "build", NULL};
        ASSERT_NE(run_cmd_in_dir(proj_dir, NULL, build_argv, out, sizeof(out),
                                 err, sizeof(err)),
                  0);
        ASSERT_STR_CONTAINS(err, "E0602");

        char escaped_c[768], escaped_bin[768];
        (void)snprintf(escaped_c, sizeof(escaped_c), "%s/pwned.c", victim_dir);
        (void)snprintf(escaped_bin, sizeof(escaped_bin), "%s/pwned%s",
                       victim_dir, WARD_EXE_SUFFIX);
        ASSERT_FALSE(exists_path(escaped_c));
        ASSERT_FALSE(exists_path(escaped_bin));
    }

    /* 2. WARD-03: `ward clean` must not delete `<outside>/.ward` via `..`,
     * absolute path, or symlink workspace member */
    {
        char outside_dir[512], outside_ward[544], sentinel[600];
        char ws_dir[512];
        (void)snprintf(outside_dir, sizeof(outside_dir), "%s/outside", root_dir);
        (void)snprintf(outside_ward, sizeof(outside_ward), "%s/.ward",
                       outside_dir);
        (void)snprintf(sentinel, sizeof(sentinel), "%s/precious.txt",
                       outside_ward);
        (void)snprintf(ws_dir, sizeof(ws_dir), "%s/ws", root_dir);
        mk_dir(outside_dir);
        mk_dir(outside_ward);
        mk_dir(ws_dir);
        ASSERT_TRUE(write_text(sentinel, "keep me"));

        char ws_toml[768];
        (void)snprintf(ws_toml, sizeof(ws_toml), "%s/scroll.toml", ws_dir);

        /* 2a. Relative traversal `../outside` */
        ASSERT_TRUE(write_text(ws_toml,
                               "[workspace]\n"
                               "members = [\"../outside\"]\n"));
        const char *clean_argv[] = {ward_bin, "clean", NULL};
        ASSERT_NE(run_cmd_in_dir(ws_dir, NULL, clean_argv, out, sizeof(out),
                                 err, sizeof(err)),
                  0);
        ASSERT_STR_CONTAINS(err, "E0602");
        ASSERT_TRUE(exists_path(sentinel));

        /* 2b. Absolute member path */
        char abs_toml[768];
        (void)snprintf(abs_toml, sizeof(abs_toml),
                       "[workspace]\nmembers = [\"%s\"]\n", outside_dir);
        ASSERT_TRUE(write_text(ws_toml, abs_toml));
        ASSERT_NE(run_cmd_in_dir(ws_dir, NULL, clean_argv, out, sizeof(out),
                                 err, sizeof(err)),
                  0);
        ASSERT_STR_CONTAINS(err, "E0602");
        ASSERT_TRUE(exists_path(sentinel));

        /* 2c. Symlink inside workspace pointing outside */
        char link_path[640];
        (void)snprintf(link_path, sizeof(link_path), "%s/link_out", ws_dir);
        ASSERT_EQ_INT(symlink(outside_dir, link_path), 0);

        char out_toml[768], out_src[640], out_main[768];
        (void)snprintf(out_toml, sizeof(out_toml), "%s/scroll.toml",
                       outside_dir);
        (void)snprintf(out_src, sizeof(out_src), "%s/src", outside_dir);
        mk_dir(out_src);
        (void)snprintf(out_main, sizeof(out_main), "%s/lib.wd", out_src);
        ASSERT_TRUE(write_text(out_toml, "[scroll]\nname = \"outside\"\n"));
        ASSERT_TRUE(write_text(out_main, "fn f() -> i32 { return 0; }\n"));

        ASSERT_TRUE(write_text(ws_toml,
                               "[workspace]\n"
                               "members = [\"link_out\"]\n"));
        ASSERT_NE(run_cmd_in_dir(ws_dir, NULL, clean_argv, out, sizeof(out),
                                 err, sizeof(err)),
                  0);
        ASSERT_STR_CONTAINS(err, "E0602");
        ASSERT_TRUE(exists_path(sentinel));

        const char *check_argv[] = {ward_bin, "check", NULL};
        ASSERT_NE(run_cmd_in_dir(ws_dir, NULL, check_argv, out, sizeof(out),
                                 err, sizeof(err)),
                  0);
        ASSERT_STR_CONTAINS(err, "E0602");
    }

    (void)ward_plat_rm_rf(root_dir);
}

int main(void) {
    RUN_TEST(test_e2e_virtual_workspace_check_build_run_clean);
    RUN_TEST(test_e2e_workspace_multiple_binaries_and_package_selection);
    RUN_TEST(test_e2e_hybrid_workspace_with_root_scroll);
    RUN_TEST(test_e2e_workspace_error_cases);
    RUN_TEST(test_e2e_cross_scroll_use_and_visibility);
    RUN_TEST(test_e2e_manifest_path_traversal_defense);
    return TEST_REPORT("workspace_e2e");
}
