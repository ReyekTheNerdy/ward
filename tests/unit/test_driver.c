#define _POSIX_C_SOURCE 200809L

#include "test_harness.h"
#include "ward/driver.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

TEST(test_parse_build_and_run_basic) {
    WardOptions opts;
    char err[256];

    const char *argv_build[] = {"ward", "build", "hello.wd"};
    ASSERT_TRUE(ward_parse_args(3, argv_build, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_BUILD);
    ASSERT_EQ_INT(opts.emit, WARD_EMIT_NONE);
    ASSERT_STREQ(opts.input_path, "hello.wd");
    ASSERT_NULL(opts.output_path);

    const char *argv_run[] = {"ward", "run", "main.wd"};
    ASSERT_TRUE(ward_parse_args(3, argv_run, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_RUN);
    ASSERT_EQ_INT(opts.emit, WARD_EMIT_NONE);
    ASSERT_STREQ(opts.input_path, "main.wd");

    const char *argv_check[] = {"ward", "check", "main.wd"};
    ASSERT_TRUE(ward_parse_args(3, argv_check, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_CHECK);
    ASSERT_STREQ(opts.input_path, "main.wd");

    const char *argv_clean[] = {"ward", "clean"};
    ASSERT_TRUE(ward_parse_args(2, argv_clean, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_CLEAN);
    ASSERT_NULL(opts.input_path);

    /* Manifest mode: build/run/check without explicit file path */
    const char *argv_manifest_build[] = {"ward", "build"};
    ASSERT_TRUE(ward_parse_args(2, argv_manifest_build, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_BUILD);
    ASSERT_NULL(opts.input_path);
}

TEST(test_parse_emit_flags_and_output_path) {
    WardOptions opts;
    char err[256];

    const char *argv_ast[] = {"ward", "build", "a.wd", "--emit=ast"};
    ASSERT_TRUE(ward_parse_args(4, argv_ast, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_BUILD);
    ASSERT_EQ_INT(opts.emit, WARD_EMIT_AST);
    ASSERT_STREQ(opts.input_path, "a.wd");

    const char *argv_mir[] = {"ward", "build", "--emit=mir", "a.wd"};
    ASSERT_TRUE(ward_parse_args(4, argv_mir, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.emit, WARD_EMIT_MIR);
    ASSERT_STREQ(opts.input_path, "a.wd");

    const char *argv_c[] = {"ward", "run", "--emit=c", "a.wd"};
    ASSERT_TRUE(ward_parse_args(4, argv_c, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_RUN);
    ASSERT_EQ_INT(opts.emit, WARD_EMIT_C);
    ASSERT_STREQ(opts.input_path, "a.wd");

    const char *argv_out[] = {"ward", "build", "a.wd", "-o", "/tmp/a_bin"};
    ASSERT_TRUE(ward_parse_args(5, argv_out, &opts, err, sizeof(err)));
    ASSERT_STREQ(opts.output_path, "/tmp/a_bin");
}

TEST(test_parse_errors_rejected) {
    WardOptions opts;
    char err[256];

    /* Missing subcommand */
    const char *argv_empty[] = {"ward"};
    ASSERT_FALSE(ward_parse_args(1, argv_empty, &opts, err, sizeof(err)));
    ASSERT_TRUE(err[0] != '\0');

    /* Unknown subcommand */
    const char *argv_bad_cmd[] = {"ward", "bogus", "a.wd"};
    ASSERT_FALSE(ward_parse_args(3, argv_bad_cmd, &opts, err, sizeof(err)));
    ASSERT_STR_CONTAINS(err, "unknown command");

    /* Invalid --emit value */
    const char *argv_bad_emit[] = {"ward", "build", "a.wd", "--emit=llvm"};
    ASSERT_FALSE(ward_parse_args(4, argv_bad_emit, &opts, err, sizeof(err)));
    ASSERT_STR_CONTAINS(err, "--emit");

    /* Unknown flag */
    const char *argv_bad_flag[] = {"ward", "build", "--bogus", "a.wd"};
    ASSERT_FALSE(ward_parse_args(4, argv_bad_flag, &opts, err, sizeof(err)));
    ASSERT_STR_CONTAINS(err, "unknown option");

    /* Missing argument for -o */
    const char *argv_bad_o[] = {"ward", "build", "a.wd", "-o"};
    ASSERT_FALSE(ward_parse_args(4, argv_bad_o, &opts, err, sizeof(err)));
    ASSERT_STR_CONTAINS(err, "-o");

    /* Extra positional file */
    const char *argv_two_files[] = {"ward", "build", "a.wd", "b.wd"};
    ASSERT_FALSE(ward_parse_args(4, argv_two_files, &opts, err, sizeof(err)));
    ASSERT_STR_CONTAINS(err, "unexpected argument");
}

TEST(test_cc_wrapper_compile_and_exec) {
    char dir_tmpl[] = "/tmp/ward_cc_test_XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    ASSERT_NOT_NULL(dir);

    char c_path[256];
    char bin_path[256];
    snprintf(c_path, sizeof(c_path), "%s/stub.c", dir);
    snprintf(bin_path, sizeof(bin_path), "%s/stub_bin", dir);

    FILE *f = fopen(c_path, "w");
    ASSERT_NOT_NULL(f);
    fputs("int main(void) { return 42; }\n", f);
    fclose(f);

    char err[256];
    int rc = ward_cc_compile_c11(NULL, c_path, bin_path, err, sizeof(err));
    ASSERT_EQ_INT(rc, 0);

    int exit_code = -1;
    ASSERT_EQ_INT(ward_exec_binary(bin_path, &exit_code), 0);
    ASSERT_EQ_INT(exit_code, 42);

    /* Invalid C source must fail compilation cleanly. */
    char bad_c_path[256];
    snprintf(bad_c_path, sizeof(bad_c_path), "%s/bad.c", dir);
    f = fopen(bad_c_path, "w");
    ASSERT_NOT_NULL(f);
    fputs("int main(void) { this is not valid C }\n", f);
    fclose(f);

    int bad_rc =
        ward_cc_compile_c11(NULL, bad_c_path, bin_path, err, sizeof(err));
    ASSERT_NE(bad_rc, 0);

    unlink(bad_c_path);
    unlink(c_path);
    unlink(bin_path);
    rmdir(dir);
}

int main(void) {
    RUN_TEST(test_parse_build_and_run_basic);
    RUN_TEST(test_parse_emit_flags_and_output_path);
    RUN_TEST(test_parse_errors_rejected);
    RUN_TEST(test_cc_wrapper_compile_and_exec);
    return TEST_REPORT("driver");
}
