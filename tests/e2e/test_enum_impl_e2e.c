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

TEST(test_e2e_enum_inherent_trait_dyn_and_bounded_comptime) {
    char dir_tmpl[] = "/tmp/ward_e2e_enum_impl_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/shapes.wd", dir);

    ASSERT_TRUE(write_text(
        wd_path,
        "trait Eval {\n"
        "    fn eval(self: &Self) -> i32;\n"
        "}\n"
        "\n"
        "enum Shape {\n"
        "    None,\n"
        "    Square(i32),\n"
        "    Rect(i32, i32)\n"
        "}\n"
        "\n"
        "impl Shape {\n"
        "    fn square(side: i32) -> Self {\n"
        "        return Self::Square(side);\n"
        "    }\n"
        "    fn area(self: &Self) -> i32 {\n"
        "        return match self {\n"
        "            Self::None => 0,\n"
        "            Self::Square(s) => (*s) * (*s),\n"
        "            Self::Rect(w, h) => (*w) * (*h),\n"
        "        };\n"
        "    }\n"
        "    fn clear(self: &mut Self) {\n"
        "        *self = Self::None;\n"
        "    }\n"
        "}\n"
        "\n"
        "impl Eval for Shape {\n"
        "    fn eval(self: &Self) -> i32 {\n"
        "        return self.area();\n"
        "    }\n"
        "}\n"
        "\n"
        "fn dyn_eval(e: &dyn Eval) -> i32 {\n"
        "    return e.eval();\n"
        "}\n"
        "\n"
        "fn static_eval(comptime T: Eval, e: &T) -> i32 {\n"
        "    return e.eval();\n"
        "}\n"
        "\n"
        "fn main() -> i32 {\n"
        "    var s: Shape = Shape::square(4);\n"
        "    let a: i32 = dyn_eval(&s);\n"
        "    let b: i32 = static_eval(Shape, &s);\n"
        "    s.clear();\n"
        "    let c: i32 = s.area();\n"
        "    let d: i32 = Shape::Rect(2, 5).area();\n"
        "    return a + b + c + d;\n"
        "}\n"));

    char out[512];
    char err[1024];
    const char *run_argv[] = {get_ward_bin(), "run", wd_path, NULL};
    int rc = run_process_capture(run_argv, out, sizeof(out), err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "enum impl run failed (rc=%d):\nout:%s\nerr:%s\n", rc,
                out, err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(err, "");

    unlink(wd_path);
    rmdir(dir);
}

TEST(test_e2e_enum_drop_and_payload_drop_order) {
    char dir_tmpl[] = "/tmp/ward_e2e_enum_drop_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/edrop.wd", dir);

    ASSERT_TRUE(write_text(
        wd_path,
        "extern \"C\" fn puts(s: *const u8) -> i32;\n"
        "\n"
        "struct Payload {\n"
        "    label: *const u8\n"
        "}\n"
        "\n"
        "impl Payload {\n"
        "    fn drop(self: &mut Self) {\n"
        "        let _ = unsafe { puts(self.label) };\n"
        "    }\n"
        "}\n"
        "\n"
        "enum Holder {\n"
        "    Empty,\n"
        "    Owned(Payload)\n"
        "}\n"
        "\n"
        "impl Holder {\n"
        "    fn drop(self: &mut Self) {\n"
        "        match self {\n"
        "            Self::Empty => { let _ = unsafe { puts(\"drop empty\") }; },\n"
        "            Self::Owned(_) => { let _ = unsafe { puts(\"drop owned\") }; },\n"
        "        };\n"
        "    }\n"
        "}\n"
        "\n"
        "fn consume(h: Holder) {\n"
        "    let _ = h;\n"
        "}\n"
        "\n"
        "fn main() -> i32 {\n"
        "    let a: Holder = Holder::Empty;\n"
        "    let b: Holder = Holder::Owned(Payload { label: \"drop payload\" });\n"
        "    let c: Holder = Holder::Empty;\n"
        "    if true {\n"
        "        consume(c);\n"
        "    }\n"
        "    return 0;\n"
        "}\n"));

    char out[1024];
    char err[1024];
    const char *run_argv[] = {get_ward_bin(), "run", wd_path, NULL};
    int rc = run_process_capture(run_argv, out, sizeof(out), err, sizeof(err));
    if (rc != 0) {
        fprintf(stderr, "enum drop run failed (rc=%d):\nout:%s\nerr:%s\n", rc,
                out, err);
    }
    ASSERT_EQ_INT(rc, 0);
    ASSERT_STREQ(err, "");
    /* c dropped inside consume, then b (enum drop before payload drop), then a */
    ASSERT_STREQ(out,
                 "drop empty\n"
                 "drop owned\n"
                 "drop payload\n"
                 "drop empty\n");

    unlink(wd_path);
    rmdir(dir);
}

TEST(test_e2e_enum_impl_cross_module_visibility) {
    char dir_tmpl[] = "/tmp/ward_e2e_enum_vis_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char mod_p[320], ok_p[320], bad_m_p[320], bad_a_p[320];
    snprintf(mod_p, sizeof(mod_p), "%s/kind.wd", dir);
    snprintf(ok_p, sizeof(ok_p), "%s/main_ok.wd", dir);
    snprintf(bad_m_p, sizeof(bad_m_p), "%s/main_bad_meth.wd", dir);
    snprintf(bad_a_p, sizeof(bad_a_p), "%s/main_bad_assoc.wd", dir);

    ASSERT_TRUE(write_text(
        mod_p,
        "pub enum Kind {\n"
        "    Low,\n"
        "    High(i32)\n"
        "}\n"
        "impl Kind {\n"
        "    pub fn make_high(x: i32) -> Self { return Self::High(x); }\n"
        "    fn secret_ctor() -> Self { return Self::Low; }\n"
        "    pub fn value(self: &Self) -> i32 {\n"
        "        return self.secret_val();\n"
        "    }\n"
        "    fn secret_val(self: &Self) -> i32 {\n"
        "        return match self {\n"
        "            Self::Low => 1,\n"
        "            Self::High(v) => *v,\n"
        "        };\n"
        "    }\n"
        "}\n"));

    ASSERT_TRUE(write_text(
        ok_p,
        "mod kind;\n"
        "use kind::Kind;\n"
        "fn main() -> i32 {\n"
        "    let k: Kind = Kind::make_high(42);\n"
        "    return k.value();\n"
        "}\n"));

    ASSERT_TRUE(write_text(
        bad_m_p,
        "mod kind;\n"
        "use kind::Kind;\n"
        "fn main() -> i32 {\n"
        "    let k: Kind = Kind::make_high(1);\n"
        "    return k.secret_val();\n"
        "}\n"));

    ASSERT_TRUE(write_text(
        bad_a_p,
        "mod kind;\n"
        "use kind::Kind;\n"
        "fn main() -> i32 {\n"
        "    let k: Kind = Kind::secret_ctor();\n"
        "    return k.value();\n"
        "}\n"));

    char out[512], err[1024];

    const char *ok_argv[] = {get_ward_bin(), "run", ok_p, NULL};
    int rc_ok = run_process_capture(ok_argv, out, sizeof(out), err, sizeof(err));
    ASSERT_EQ_INT(rc_ok, 42);
    ASSERT_STREQ(err, "");

    const char *bm_argv[] = {get_ward_bin(), "check", bad_m_p, NULL};
    int rc_bm = run_process_capture(bm_argv, out, sizeof(out), err, sizeof(err));
    ASSERT_NE(rc_bm, 0);
    ASSERT_STR_CONTAINS(err, "E0311");

    const char *ba_argv[] = {get_ward_bin(), "check", bad_a_p, NULL};
    int rc_ba = run_process_capture(ba_argv, out, sizeof(out), err, sizeof(err));
    ASSERT_NE(rc_ba, 0);
    ASSERT_STR_CONTAINS(err, "E0311");

    unlink(bad_a_p);
    unlink(bad_m_p);
    unlink(ok_p);
    unlink(mod_p);
    rmdir(dir);
}

int main(void) {
    RUN_TEST(test_e2e_enum_inherent_trait_dyn_and_bounded_comptime);
    RUN_TEST(test_e2e_enum_drop_and_payload_drop_order);
    RUN_TEST(test_e2e_enum_impl_cross_module_visibility);
    return TEST_REPORT("enum_impl_e2e");
}
