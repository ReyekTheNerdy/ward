#include "test_harness.h"
#include "ward/platform.h"

#include <stdio.h>
#include <string.h>

static void test_platform_mkdtemp_and_rm_rf(void) {
    char dir[512];
    ASSERT_EQ(ward_plat_mkdtemp("ward_plat_test_", dir, sizeof(dir)), 0);
    ASSERT_TRUE(ward_plat_is_dir(dir));
    ASSERT_FALSE(ward_plat_is_file(dir));

    char sub[600];
    (void)snprintf(sub, sizeof(sub), "%s/nested", dir);
    ASSERT_EQ(ward_plat_mkdir(sub), 0);
    /* Second mkdir on existing dir succeeds (idempotent). */
    ASSERT_EQ(ward_plat_mkdir(sub), 0);
    ASSERT_TRUE(ward_plat_is_dir(sub));

    char file_path[640];
    (void)snprintf(file_path, sizeof(file_path), "%s/hello.txt", sub);
    FILE *f = fopen(file_path, "wb");
    ASSERT_TRUE(f != NULL);
    fputs("ward\n", f);
    fclose(f);

    ASSERT_TRUE(ward_plat_is_file(file_path));
    ASSERT_FALSE(ward_plat_is_dir(file_path));

    char resolved[1024];
    ASSERT_TRUE(ward_plat_realpath(sub, resolved, sizeof(resolved)));
    ASSERT_TRUE(strstr(resolved, "nested") != NULL);

    ASSERT_EQ(ward_plat_rm_rf(dir), 0);
    ASSERT_FALSE(ward_plat_is_dir(dir));
    /* rm_rf on nonexistent path is a safe no-op. */
    ASSERT_EQ(ward_plat_rm_rf(dir), 0);
}

static void test_platform_run_process(void) {
    char err_buf[256];
    char *const ok_argv[] = {(char *)"true", NULL};
    int rc = ward_plat_run_process("true", ok_argv, err_buf, sizeof(err_buf));
    ASSERT_EQ(rc, 0);

    char *const fail_argv[] = {(char *)"false", NULL};
    rc = ward_plat_run_process("false", fail_argv, err_buf, sizeof(err_buf));
    ASSERT_TRUE(rc != 0);
}

int main(void) {
    RUN_TEST(test_platform_mkdtemp_and_rm_rf);
    RUN_TEST(test_platform_run_process);
    return TEST_REPORT("platform");
}
