#define _POSIX_C_SOURCE 200809L

#include "test_harness.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef WARD_BIN
#define WARD_BIN "./build/san/bin/ward"
#endif

static int run_cmd(const char *const *argv, char *out_buf, size_t out_size,
                   char *err_buf, size_t err_size) {
    if (out_buf != NULL && out_size > 0) {
        out_buf[0] = '\0';
    }
    if (err_buf != NULL && err_size > 0) {
        err_buf[0] = '\0';
    }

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
        (void)dup2(out_pipe[1], STDOUT_FILENO);
        (void)dup2(err_pipe[1], STDERR_FILENO);
        close(out_pipe[0]);
        close(out_pipe[1]);
        close(err_pipe[0]);
        close(err_pipe[1]);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }

    close(out_pipe[1]);
    close(err_pipe[1]);

    if (out_buf != NULL && out_size > 0) {
        size_t used = 0;
        for (;;) {
            char tmp[256];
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
        for (;;) {
            char tmp[256];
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

/* E2E Test 1: Multi-file program with `mod`, `pub`, `use`, `sub/mod.wd`,
 * same-name private helpers across modules, duplicate `extern "C"` decls,
 * and `--emit=c` verifying module-qualified C symbol mangling. */
TEST(test_v02_step5_e2e_multifile_modules_and_mangling) {
    char dir_tmpl[] = "/tmp/ward_v02_s5_ok_XXXXXX";
    char *tmp_dir = mkdtemp(dir_tmpl);
    ASSERT_TRUE(tmp_dir != NULL);

    char sub_dir[544];
    (void)snprintf(sub_dir, sizeof(sub_dir), "%s/sub", tmp_dir);
    ASSERT_EQ_INT(mkdir(sub_dir, 0755), 0);

    char p[640];
    /* math.wd */
    (void)snprintf(p, sizeof(p), "%s/math.wd", tmp_dir);
    ASSERT_TRUE(write_text(
        p,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "fn helper(x: i32) -> i32 { return x + 7; }\n"
        "pub fn add_bias(x: i32) -> i32 {\n"
        "    unsafe { puts(\"math:ok\"); }\n"
        "    return helper(x);\n"
        "}\n"));

    /* sub/mod.wd + sub/inner.wd */
    (void)snprintf(p, sizeof(p), "%s/inner.wd", sub_dir);
    ASSERT_TRUE(write_text(
        p,
        "fn helper(x: i32) -> i32 { return x * 3; }\n"
        "pub struct Counter {\n"
        "    pub tag: i32,\n"
        "    value: i32,\n"
        "}\n"
        "impl Counter {\n"
        "    pub fn new(t: i32, v: i32) -> Counter {\n"
        "        return Counter { tag: t, value: v };\n"
        "    }\n"
        "    pub fn compute(&self) -> i32 {\n"
        "        return helper(self.value) + self.tag;\n"
        "    }\n"
        "}\n"));

    (void)snprintf(p, sizeof(p), "%s/mod.wd", sub_dir);
    ASSERT_TRUE(write_text(
        p,
        "mod inner;\n"
        "pub use inner::Counter;\n"
        "pub const OFFSET: i32 = 5;\n"));

    /* main.wd */
    char main_p[640];
    (void)snprintf(main_p, sizeof(main_p), "%s/main.wd", tmp_dir);
    ASSERT_TRUE(write_text(
        main_p,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "mod math;\n"
        "mod sub;\n"
        "use math::add_bias;\n"
        "use sub::{Counter, OFFSET};\n"
        "fn helper(x: i32) -> i32 { return x + 1; }\n"
        "fn main() -> i32 {\n"
        "    let c: Counter = Counter::new(4, 5);\n"
        "    let a: i32 = add_bias(10);\n"       /* 17 */
        "    let b: i32 = c.compute();\n"        /* 5*3 + 4 = 19 */
        "    let d: i32 = helper(OFFSET);\n"     /* 5 + 1 = 6 */
        "    unsafe { puts(\"main:done\"); }\n"
        "    return a + b + d;\n"                /* 17 + 19 + 6 = 42 */
        "}\n"));

    /* Verify --emit=c has module-qualified symbols */
    const char *emit_argv[] = {WARD_BIN, "build", main_p, "--emit=c", NULL};
    char c_out[32768];
    char err[4096];
    int rc = run_cmd(emit_argv, c_out, sizeof(c_out), err, sizeof(err));
    if (rc != 0) {
        fprintf(stderr, "emit=c failed (rc=%d):\n%s\n", rc, err);
    }
    ASSERT_EQ_INT(rc, 0);
    ASSERT_STR_CONTAINS(c_out, "ward_math__helper");
    ASSERT_STR_CONTAINS(c_out, "ward_math__add_bias");
    ASSERT_STR_CONTAINS(c_out, "ward_sub__inner__helper");
    ASSERT_STR_CONTAINS(c_out, "ward_helper");

    /* Verify ward run executes and returns 42 with exact stdout */
    const char *run_argv[] = {WARD_BIN, "run", main_p, NULL};
    char run_out[2048];
    rc = run_cmd(run_argv, run_out, sizeof(run_out), err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "ward run failed (rc=%d)\nout:%s\nerr:%s\n", rc, run_out,
                err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(run_out, "math:ok\nmain:done\n");

    char rm_p[640];
    (void)snprintf(rm_p, sizeof(rm_p), "%s/inner.wd", sub_dir);
    (void)unlink(rm_p);
    (void)snprintf(rm_p, sizeof(rm_p), "%s/mod.wd", sub_dir);
    (void)unlink(rm_p);
    (void)rmdir(sub_dir);
    (void)snprintf(rm_p, sizeof(rm_p), "%s/math.wd", tmp_dir);
    (void)unlink(rm_p);
    (void)unlink(main_p);
    (void)rmdir(tmp_dir);
}

/* E2E Test 2: CLI `ward check` rejects private access, missing module, and
 * circular module files with E0311 / E0312. */
TEST(test_v02_step5_e2e_should_fail_visibility_and_cycles) {
    char dir_tmpl[] = "/tmp/ward_v02_s5_bad_XXXXXX";
    char *tmp_dir = mkdtemp(dir_tmpl);
    ASSERT_TRUE(tmp_dir != NULL);

    char p[640], main_p[640];
    (void)snprintf(p, sizeof(p), "%s/priv.wd", tmp_dir);
    ASSERT_TRUE(write_text(
        p,
        "fn secret() -> i32 { return 1; }\n"
        "pub struct Item { hidden: i32 }\n"
        "impl Item {\n"
        "    pub fn new() -> Item { return Item { hidden: 2 }; }\n"
        "}\n"));

    (void)snprintf(main_p, sizeof(main_p), "%s/main.wd", tmp_dir);

    /* Private function import */
    ASSERT_TRUE(write_text(
        main_p,
        "mod priv;\n"
        "use priv::secret;\n"
        "fn main() -> i32 { return secret(); }\n"));
    const char *chk_argv[] = {WARD_BIN, "check", main_p, NULL};
    char out[1024], err[4096];
    int rc = run_cmd(chk_argv, out, sizeof(out), err, sizeof(err));
    ASSERT_TRUE(rc != 0);
    ASSERT_STR_CONTAINS(err, "E0311");

    /* Private field access */
    ASSERT_TRUE(write_text(
        main_p,
        "mod priv;\n"
        "use priv::Item;\n"
        "fn main() -> i32 { let it: Item = Item::new(); return it.hidden; }\n"));
    rc = run_cmd(chk_argv, out, sizeof(out), err, sizeof(err));
    ASSERT_TRUE(rc != 0);
    ASSERT_STR_CONTAINS(err, "E0311");

    /* Missing module */
    ASSERT_TRUE(write_text(
        main_p,
        "mod does_not_exist;\n"
        "fn main() -> i32 { return 0; }\n"));
    rc = run_cmd(chk_argv, out, sizeof(out), err, sizeof(err));
    ASSERT_TRUE(rc != 0);
    ASSERT_STR_CONTAINS(err, "E0312");

    /* Circular module */
    char a_p[640], b_p[640];
    (void)snprintf(a_p, sizeof(a_p), "%s/a.wd", tmp_dir);
    (void)snprintf(b_p, sizeof(b_p), "%s/b.wd", tmp_dir);
    ASSERT_TRUE(write_text(main_p, "mod a;\nfn main() -> i32 { return 0; }\n"));
    ASSERT_TRUE(write_text(a_p, "mod b;\npub fn f() -> i32 { return 1; }\n"));
    ASSERT_TRUE(write_text(b_p, "mod a;\npub fn g() -> i32 { return 2; }\n"));
    rc = run_cmd(chk_argv, out, sizeof(out), err, sizeof(err));
    ASSERT_TRUE(rc != 0);
    ASSERT_STR_CONTAINS(err, "E0312");
    ASSERT_STR_CONTAINS(err, "circular");

    (void)unlink(a_p);
    (void)unlink(b_p);
    (void)unlink(p);
    (void)unlink(main_p);
    (void)rmdir(tmp_dir);
}

int main(void) {
    RUN_TEST(test_v02_step5_e2e_multifile_modules_and_mangling);
    RUN_TEST(test_v02_step5_e2e_should_fail_visibility_and_cycles);
    return TEST_REPORT("v02_step5_e2e");
}
