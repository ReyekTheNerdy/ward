#ifndef WARD_PLATFORM_H
#define WARD_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>

#ifdef _WIN32
#define WARD_EXE_SUFFIX ".exe"
#else
#define WARD_EXE_SUFFIX ""
#endif

/* Spawn a subprocess with NULL-terminated argv[], capturing stderr into
 * err_buf. Returns the child exit code (>= 0), or -1 on spawn/wait error. */
int ward_plat_run_process(const char *program, char *const *argv,
                          char *err_buf, size_t err_buf_size);

/* Execute a compiled binary with optional arguments, storing its exit code in
 * *out_exit_code. Returns 0 if the binary exited normally, -1 otherwise. */
int ward_plat_exec_binary_args(const char *bin_path, const char *const *args,
                               size_t arg_count, int *out_exit_code);
int ward_plat_exec_binary(const char *bin_path, int *out_exit_code);

/* Path queries & directory operations. */
bool ward_plat_is_dir(const char *path);
bool ward_plat_is_file(const char *path);
int  ward_plat_mkdir(const char *path);
int  ward_plat_remove_file(const char *path);
int  ward_plat_rmdir(const char *path);
int  ward_plat_rm_rf(const char *path);

/* Create a unique temporary directory with the given prefix (e.g. "ward_drv_")
 * and write its path into out_buf. Returns 0 on success, -1 on failure. */
int  ward_plat_mkdtemp(const char *prefix, char *out_buf, size_t out_size);

/* Resolve path to an absolute canonical path into out_buf.
 * Returns true on success, false if resolution failed. */
bool ward_plat_realpath(const char *path, char *out_buf, size_t out_size);

/* Append one argument to a Windows CreateProcess command line buffer using
 * exact CommandLineToArgvW backslash/quote escaping rules. Exposed across
 * platforms for unit testing. */
bool ward_plat_win_append_arg(char *dst, size_t cap, size_t *len,
                              const char *arg);

#endif /* WARD_PLATFORM_H */
