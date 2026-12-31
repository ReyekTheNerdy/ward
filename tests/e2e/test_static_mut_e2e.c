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

TEST(test_e2e_static_mut_pure_ward_global_bump_allocator) {
    char dir_tmpl[] = "/tmp/ward_e2e_smut_alloc_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char wd_path[256];
    snprintf(wd_path, sizeof(wd_path), "%s/galloc.wd", dir);

    ASSERT_TRUE(write_text(
        wd_path,
        "const HEAP_CAP: usize = 128;\n"
        "\n"
        "struct GlobalBump {\n"
        "    used: usize,\n"
        "    allocs: i32\n"
        "}\n"
        "\n"
        "impl GlobalBump {\n"
        "    fn reserve(self: &mut Self, n: usize) -> Option<usize> {\n"
        "        if self.used + n > HEAP_CAP {\n"
        "            return None;\n"
        "        }\n"
        "        let off: usize = self.used;\n"
        "        self.used = self.used + n;\n"
        "        self.allocs = self.allocs + 1;\n"
        "        return Some(off);\n"
        "    }\n"
        "}\n"
        "\n"
        "static mut HEAP_MEM: [u8; HEAP_CAP] = [0; HEAP_CAP];\n"
        "static mut BUMP: GlobalBump = GlobalBump { used: 0, allocs: 0 };\n"
        "static mut LAST_PTR: *mut u8 = (0 as usize) as *mut u8;\n"
        "static mut LAST_LEN: Option<usize> = None;\n"
        "\n"
        "fn global_alloc(n: usize) -> Option<*mut u8> {\n"
        "    unsafe {\n"
        "        let off: usize = BUMP.reserve(n)?;\n"
        "        let p: *mut u8 = (&mut HEAP_MEM[off]) as *mut u8;\n"
        "        LAST_PTR = p;\n"
        "        LAST_LEN = Some(n);\n"
        "        return Some(p);\n"
        "    }\n"
        "}\n"
        "\n"
        "fn main() -> i32 {\n"
        "    let p1: *mut u8 = match global_alloc(8) {\n"
        "        Some(p) => p,\n"
        "        None => { return 1; },\n"
        "    };\n"
        "    let p2: *mut u8 = match global_alloc(16) {\n"
        "        Some(p) => p,\n"
        "        None => { return 2; },\n"
        "    };\n"
        "    unsafe {\n"
        "        p1.write(15);\n"
        "        p2.write(25);\n"
        "        let sum: i32 = (p1.read() as i32) + (LAST_PTR.read() as i32);\n"
        "        let count: i32 = BUMP.allocs;\n"
        "        let ok_len: bool = match LAST_LEN {\n"
        "            Some(n) => n == 16,\n"
        "            None => false,\n"
        "        };\n"
        "        if ok_len {\n"
        "            return sum + count;\n"
        "        }\n"
        "        return 3;\n"
        "    }\n"
        "}\n"));

    char out[512];
    char err[1024];
    const char *run_argv[] = {get_ward_bin(), "run", wd_path, NULL};
    int rc = run_process_capture(run_argv, out, sizeof(out), err, sizeof(err));
    if (rc != 42) {
        fprintf(stderr, "static mut alloc run failed (rc=%d):\nout:%s\nerr:%s\n",
                rc, out, err);
    }
    ASSERT_EQ_INT(rc, 42);
    ASSERT_STREQ(err, "");

    unlink(wd_path);
    rmdir(dir);
}

TEST(test_e2e_static_mut_cross_module_visibility_and_unsafe) {
    char dir_tmpl[] = "/tmp/ward_e2e_smut_mod_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char mod_p[320], ok_p[320], vis_p[320], safe_p[320];
    snprintf(mod_p, sizeof(mod_p), "%s/rt.wd", dir);
    snprintf(ok_p, sizeof(ok_p), "%s/main_ok.wd", dir);
    snprintf(vis_p, sizeof(vis_p), "%s/main_vis.wd", dir);
    snprintf(safe_p, sizeof(safe_p), "%s/main_safe.wd", dir);

    ASSERT_TRUE(write_text(
        mod_p,
        "pub static mut SHARED: i32 = 10;\n"
        "static mut SECRET: i32 = 30;\n"
        "pub fn bump_secret() -> i32 {\n"
        "    unsafe {\n"
        "        SECRET = SECRET + 2;\n"
        "        return SECRET;\n"
        "    }\n"
        "}\n"));

    ASSERT_TRUE(write_text(
        ok_p,
        "mod rt;\n"
        "use rt::{SHARED, bump_secret};\n"
        "fn main() -> i32 {\n"
        "    let s: i32 = bump_secret();\n"
        "    unsafe {\n"
        "        let r: &mut i32 = &mut SHARED;\n"
        "        return *r + s;\n"
        "    }\n"
        "}\n"));

    ASSERT_TRUE(write_text(
        vis_p,
        "mod rt;\n"
        "use rt::SECRET;\n"
        "fn main() -> i32 { return unsafe { SECRET }; }\n"));

    ASSERT_TRUE(write_text(
        safe_p,
        "mod rt;\n"
        "use rt::SHARED;\n"
        "fn main() -> i32 { return SHARED; }\n"));

    char out[512], err[1024];

    const char *ok_argv[] = {get_ward_bin(), "run", ok_p, NULL};
    int rc_ok = run_process_capture(ok_argv, out, sizeof(out), err, sizeof(err));
    if (rc_ok != 42) {
        fprintf(stderr, "mod static mut failed (rc=%d):\n%s\n", rc_ok, err);
    }
    ASSERT_EQ_INT(rc_ok, 42);
    ASSERT_STREQ(err, "");

    const char *vis_argv[] = {get_ward_bin(), "check", vis_p, NULL};
    int rc_vis =
        run_process_capture(vis_argv, out, sizeof(out), err, sizeof(err));
    ASSERT_NE(rc_vis, 0);
    ASSERT_STR_CONTAINS(err, "E0311");

    const char *safe_argv[] = {get_ward_bin(), "check", safe_p, NULL};
    int rc_safe =
        run_process_capture(safe_argv, out, sizeof(out), err, sizeof(err));
    ASSERT_NE(rc_safe, 0);
    ASSERT_STR_CONTAINS(err, "E0304");

    unlink(safe_p);
    unlink(vis_p);
    unlink(ok_p);
    unlink(mod_p);
    rmdir(dir);
}

int main(void) {
    RUN_TEST(test_e2e_static_mut_pure_ward_global_bump_allocator);
    RUN_TEST(test_e2e_static_mut_cross_module_visibility_and_unsafe);
    return TEST_REPORT("static_mut_e2e");
}
