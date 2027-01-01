#define _POSIX_C_SOURCE 200809L

#include "test_harness.h"
#include "ward/driver.h"
#include "ward/platform.h"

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

    const char *argv_pkg_short[] = {"ward", "run", "-p", "my_app"};
    ASSERT_TRUE(ward_parse_args(4, argv_pkg_short, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_RUN);
    ASSERT_STREQ(opts.package_name, "my_app");

    const char *argv_pkg_long[] = {"ward", "build", "--package", "lib_a"};
    ASSERT_TRUE(ward_parse_args(4, argv_pkg_long, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_BUILD);
    ASSERT_STREQ(opts.package_name, "lib_a");

    const char *argv_pkg_eq[] = {"ward", "check", "--package=lib_b"};
    ASSERT_TRUE(ward_parse_args(3, argv_pkg_eq, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_CHECK);
    ASSERT_STREQ(opts.package_name, "lib_b");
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

    /* Missing argument for -p / --package */
    const char *argv_bad_p[] = {"ward", "build", "-p"};
    ASSERT_FALSE(ward_parse_args(3, argv_bad_p, &opts, err, sizeof(err)));
    ASSERT_STR_CONTAINS(err, "-p");

    const char *argv_bad_pkg[] = {"ward", "build", "--package="};
    ASSERT_FALSE(ward_parse_args(3, argv_bad_pkg, &opts, err, sizeof(err)));
    ASSERT_STR_CONTAINS(err, "--package");

    /* Extra positional file */
    const char *argv_two_files[] = {"ward", "build", "a.wd", "b.wd"};
    ASSERT_FALSE(ward_parse_args(4, argv_two_files, &opts, err, sizeof(err)));
    ASSERT_STR_CONTAINS(err, "unexpected argument");

    /* Lowercase -v is not a valid version flag (must use -V) */
    const char *argv_lower_v[] = {"ward", "-v"};
    ASSERT_FALSE(ward_parse_args(2, argv_lower_v, &opts, err, sizeof(err)));

    /* Extra argument after --version is rejected */
    const char *argv_ver_extra[] = {"ward", "--version", "extra"};
    ASSERT_FALSE(ward_parse_args(3, argv_ver_extra, &opts, err, sizeof(err)));
    ASSERT_STR_CONTAINS(err, "unexpected argument");
}

TEST(test_parse_help_and_version_flags) {
    WardOptions opts;
    char err[256];

    const char *argv_help[] = {"ward", "--help"};
    ASSERT_TRUE(ward_parse_args(2, argv_help, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_HELP);

    const char *argv_h[] = {"ward", "-h"};
    ASSERT_TRUE(ward_parse_args(2, argv_h, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_HELP);

    const char *argv_sub_help[] = {"ward", "build", "--help"};
    ASSERT_TRUE(ward_parse_args(3, argv_sub_help, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_HELP);

    const char *argv_sub_h[] = {"ward", "run", "-h"};
    ASSERT_TRUE(ward_parse_args(3, argv_sub_h, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_HELP);

    const char *argv_ver[] = {"ward", "--version"};
    ASSERT_TRUE(ward_parse_args(2, argv_ver, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_VERSION);

    const char *argv_V[] = {"ward", "-V"};
    ASSERT_TRUE(ward_parse_args(2, argv_V, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_VERSION);
}

static void read_tmpfile(FILE *f, char *buf, size_t buf_size) {
    fflush(f);
    rewind(f);
    size_t n = fread(buf, 1, buf_size - 1, f);
    buf[n] = '\0';
}

TEST(test_driver_help_and_version_output) {
    WardOptions opts;
    char err[256];
    char out_buf[2048];
    char err_buf[256];

    /* --help */
    const char *argv_help[] = {"ward", "--help"};
    ASSERT_TRUE(ward_parse_args(2, argv_help, &opts, err, sizeof(err)));
    FILE *out_f = tmpfile();
    FILE *err_f = tmpfile();
    ASSERT_NOT_NULL(out_f);
    ASSERT_NOT_NULL(err_f);
    int rc_help = ward_driver_run(&opts, out_f, err_f);
    read_tmpfile(out_f, out_buf, sizeof(out_buf));
    read_tmpfile(err_f, err_buf, sizeof(err_buf));
    fclose(out_f);
    fclose(err_f);

    ASSERT_EQ_INT(rc_help, 0);
    ASSERT_STREQ(err_buf, "");
    ASSERT_STR_CONTAINS(out_buf, "Usage:");
    ASSERT_STR_CONTAINS(out_buf, "build");
    ASSERT_STR_CONTAINS(out_buf, "run");
    ASSERT_STR_CONTAINS(out_buf, "check");
    ASSERT_STR_CONTAINS(out_buf, "clean");
    ASSERT_STR_CONTAINS(out_buf, "-h, --help");
    ASSERT_STR_CONTAINS(out_buf, "-V, --version");

    /* --version */
    const char *argv_ver[] = {"ward", "--version"};
    ASSERT_TRUE(ward_parse_args(2, argv_ver, &opts, err, sizeof(err)));
    out_f = tmpfile();
    err_f = tmpfile();
    ASSERT_NOT_NULL(out_f);
    ASSERT_NOT_NULL(err_f);
    int rc_ver = ward_driver_run(&opts, out_f, err_f);
    read_tmpfile(out_f, out_buf, sizeof(out_buf));
    read_tmpfile(err_f, err_buf, sizeof(err_buf));
    fclose(out_f);
    fclose(err_f);

    ASSERT_EQ_INT(rc_ver, 0);
    ASSERT_STREQ(err_buf, "");
    char expected_ver[64];
    snprintf(expected_ver, sizeof(expected_ver), "ward %s\n", WARD_VERSION);
    ASSERT_STREQ(out_buf, expected_ver);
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

TEST(test_parse_run_forwarded_args_after_double_dash) {
    WardOptions opts;
    char err[256];

    const char *argv1[] = {"ward", "run", "main.wd", "--", "alpha", "-v",
                           "--flag=1"};
    ASSERT_TRUE(ward_parse_args(7, argv1, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_RUN);
    ASSERT_STREQ(opts.input_path, "main.wd");
    ASSERT_EQ_UINT(opts.run_arg_count, 3);
    ASSERT_STREQ(opts.run_args[0], "alpha");
    ASSERT_STREQ(opts.run_args[1], "-v");
    ASSERT_STREQ(opts.run_args[2], "--flag=1");

    const char *argv2[] = {"ward", "run", "--", "--help", "beta"};
    ASSERT_TRUE(ward_parse_args(5, argv2, &opts, err, sizeof(err)));
    ASSERT_EQ_INT(opts.cmd, WARD_CMD_RUN);
    ASSERT_NULL(opts.input_path);
    ASSERT_EQ_UINT(opts.run_arg_count, 2);
    ASSERT_STREQ(opts.run_args[0], "--help");
    ASSERT_STREQ(opts.run_args[1], "beta");

    /* '--' is rejected on non-run commands */
    const char *argv_bad[] = {"ward", "build", "main.wd", "--", "alpha"};
    ASSERT_FALSE(ward_parse_args(5, argv_bad, &opts, err, sizeof(err)));
    ASSERT_STR_CONTAINS(err, "--");
}

TEST(test_platform_ward08_win_arg_quoting) {
    char buf[256];
    size_t len = 0;
    buf[0] = '\0';

    /* Plain arg (no quoting needed) */
    ASSERT_TRUE(ward_plat_win_append_arg(buf, sizeof(buf), &len, "cc"));
    ASSERT_STREQ(buf, "cc");

    /* Empty arg -> "" */
    ASSERT_TRUE(ward_plat_win_append_arg(buf, sizeof(buf), &len, ""));
    ASSERT_STREQ(buf, "cc \"\"");

    /* Space + trailing backslash must double trailing backslash before closing quote */
    len = 0;
    buf[0] = '\0';
    ASSERT_TRUE(
        ward_plat_win_append_arg(buf, sizeof(buf), &len, "C:\\my dir\\"));
    ASSERT_STREQ(buf, "\"C:\\my dir\\\\\"");

    /* Backslashes immediately before embedded quote must be doubled + escape quote */
    len = 0;
    buf[0] = '\0';
    ASSERT_TRUE(ward_plat_win_append_arg(buf, sizeof(buf), &len, "a\\\\\"b"));
    ASSERT_STREQ(buf, "\"a\\\\\\\\\\\"b\"");

    /* Backslashes NOT before quote or end stay literal */
    len = 0;
    buf[0] = '\0';
    ASSERT_TRUE(ward_plat_win_append_arg(buf, sizeof(buf), &len, "a\\b c"));
    ASSERT_STREQ(buf, "\"a\\b c\"");
}

int main(void) {
    RUN_TEST(test_parse_build_and_run_basic);
    RUN_TEST(test_parse_emit_flags_and_output_path);
    RUN_TEST(test_parse_errors_rejected);
    RUN_TEST(test_parse_help_and_version_flags);
    RUN_TEST(test_driver_help_and_version_output);
    RUN_TEST(test_cc_wrapper_compile_and_exec);
    RUN_TEST(test_parse_run_forwarded_args_after_double_dash);
    RUN_TEST(test_platform_ward08_win_arg_quoting);
    return TEST_REPORT("driver");
}
