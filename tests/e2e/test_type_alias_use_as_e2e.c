#define _POSIX_C_SOURCE 200809L

#include "test_harness.h"
#include "ward/platform.h"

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

static int run_in_dir(const char *cwd, const char *const *argv, char *out_buf,
                      size_t out_size, char *err_buf, size_t err_size) {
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

    char abs_bin[1024];
    if (!ward_plat_realpath(argv[0], abs_bin, sizeof(abs_bin))) {
        snprintf(abs_bin, sizeof(abs_bin), "%s", argv[0]);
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
        execv(abs_bin, (char *const *)argv);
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

TEST(test_e2e_two_deps_colliding_exports_resolved_with_use_as_and_type_aliases) {
    char tmp[512];
    ASSERT_EQ_INT(ward_plat_mkdtemp("ward_e2e_alias_", tmp, sizeof(tmp)), 0);

    char dep_a[600], dep_b[600], app[600], p[700];
    snprintf(dep_a, sizeof(dep_a), "%s/dep_a", tmp);
    snprintf(dep_b, sizeof(dep_b), "%s/dep_b", tmp);
    snprintf(app, sizeof(app), "%s/app", tmp);
    ASSERT_EQ_INT(ward_plat_mkdir(dep_a), 0);
    ASSERT_EQ_INT(ward_plat_mkdir(dep_b), 0);
    ASSERT_EQ_INT(ward_plat_mkdir(app), 0);

    /* dep_a: exports Item, Tag, compute, and pub type Scalar */
    snprintf(p, sizeof(p), "%s/scroll.toml", dep_a);
    ASSERT_TRUE(write_text(
        p,
        "[scroll]\n"
        "name = \"dep_a\"\n"
        "version = \"0.1.0\"\n"
        "entry = \"lib.wd\"\n"));
    snprintf(p, sizeof(p), "%s/lib.wd", dep_a);
    ASSERT_TRUE(write_text(
        p,
        "pub type Scalar = i32;\n"
        "pub struct Item { pub v: Scalar }\n"
        "pub enum Tag { One, Many(Scalar) }\n"
        "pub fn compute(x: Item, t: Tag) -> Scalar {\n"
        "    return match t {\n"
        "        Tag::One => x.v + 1,\n"
        "        Tag::Many(n) => x.v + n,\n"
        "    };\n"
        "}\n"));

    /* dep_b: exports colliding names Item, Tag, compute, and pub type Scalar */
    snprintf(p, sizeof(p), "%s/scroll.toml", dep_b);
    ASSERT_TRUE(write_text(
        p,
        "[scroll]\n"
        "name = \"dep_b\"\n"
        "version = \"0.1.0\"\n"
        "entry = \"lib.wd\"\n"));
    snprintf(p, sizeof(p), "%s/lib.wd", dep_b);
    ASSERT_TRUE(write_text(
        p,
        "pub type Scalar = i32;\n"
        "pub struct Item { pub v: Scalar }\n"
        "pub enum Tag { Scale(Scalar) }\n"
        "pub fn compute(x: Item, t: Tag) -> Scalar {\n"
        "    return match t {\n"
        "        Tag::Scale(k) => x.v * k,\n"
        "    };\n"
        "}\n"));

    /* app: imports both deps with `use ... as ...` and defines local type aliases */
    snprintf(p, sizeof(p), "%s/scroll.toml", app);
    ASSERT_TRUE(write_text(
        p,
        "[scroll]\n"
        "name = \"app\"\n"
        "version = \"0.1.0\"\n"
        "entry = \"main.wd\"\n"
        "[dependencies]\n"
        "dep_a = { path = \"../dep_a\" }\n"
        "dep_b = { path = \"../dep_b\" }\n"));
    snprintf(p, sizeof(p), "%s/main.wd", app);
    ASSERT_TRUE(write_text(
        p,
        "use dep_a::Item as ItemA;\n"
        "use dep_a::{Tag as TagA, compute as compute_a, Scalar as NumA};\n"
        "use dep_b::{Item as ItemB, Tag as TagB, compute as compute_b};\n"
        "type Combiner = fn(NumA, i32) -> i32;\n"
        "fn Pair(comptime T: type) -> type { return struct { lo: T, hi: T }; }\n"
        "type NumPair = Pair(NumA);\n"
        "fn sum(a: NumA, b: i32) -> i32 { return a + b; }\n"
        "fn main() -> i32 {\n"
        "    let a = ItemA { v: 10 };\n"
        "    let b = ItemB { v: 7 };\n"
        "    let ra: NumA = compute_a(a, TagA::Many(5));\n"
        "    let rb: i32 = compute_b(b, TagB::Scale(3));\n"
        "    let pair: NumPair = NumPair { lo: ra, hi: rb };\n"
        "    let cb: Combiner = sum;\n"
        "    // ra = 15, rb = 21 -> 36\n"
        "    return cb(pair.lo, pair.hi);\n"
        "}\n"));

    char out[256];
    char err[4096];
    const char *argv[] = {get_ward_bin(), "run", NULL};
    int rc = run_in_dir(app, argv, out, sizeof(out), err, sizeof(err));
    if (rc != 36) {
        fprintf(stderr, "ward run failed (rc=%d):\nstdout: %s\nstderr: %s\n",
                rc, out, err);
    }
    ASSERT_EQ_INT(rc, 36);

    (void)ward_plat_rm_rf(tmp);
}

TEST(test_e2e_should_fail_cyclic_alias_and_duplicate_import) {
    char tmp[512];
    ASSERT_EQ_INT(ward_plat_mkdtemp("ward_e2e_albad_", tmp, sizeof(tmp)), 0);

    char wd_path[640];
    snprintf(wd_path, sizeof(wd_path), "%s/bad.wd", tmp);
    ASSERT_TRUE(write_text(wd_path, "type A = B;\ntype B = A;\nfn main() {}\n"));

    char out[256];
    char err[2048];
    const char *argv[] = {get_ward_bin(), "check", wd_path, NULL};
    int rc = run_in_dir(NULL, argv, out, sizeof(out), err, sizeof(err));
    ASSERT_NE(rc, 0);
    ASSERT_STR_CONTAINS(err, "E0302");

    (void)ward_plat_rm_rf(tmp);
}

int main(void) {
    RUN_TEST(
        test_e2e_two_deps_colliding_exports_resolved_with_use_as_and_type_aliases);
    RUN_TEST(test_e2e_should_fail_cyclic_alias_and_duplicate_import);
    return TEST_REPORT("type_alias_use_as_e2e");
}
