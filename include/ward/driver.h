#ifndef WARD_DRIVER_H
#define WARD_DRIVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#ifndef WARD_VERSION
#define WARD_VERSION "0.2.0"
#endif

typedef enum WardCommand {
    WARD_CMD_NONE = 0,
    WARD_CMD_BUILD,
    WARD_CMD_RUN,
    WARD_CMD_CHECK,
    WARD_CMD_CLEAN,
    WARD_CMD_HELP,
    WARD_CMD_VERSION
} WardCommand;

typedef enum WardEmitKind {
    WARD_EMIT_NONE = 0,
    WARD_EMIT_AST,
    WARD_EMIT_MIR,
    WARD_EMIT_C
} WardEmitKind;

typedef struct WardOptions {
    WardCommand cmd;
    WardEmitKind emit;
    const char *input_path;
    const char *output_path;
    const char *package_name;
    const char *cc_path;
    const char *const *run_args;
    size_t run_arg_count;
} WardOptions;

bool ward_parse_args(int argc, const char *const *argv, WardOptions *out_opts,
                     char *err_buf, size_t err_buf_size);

int ward_cc_compile_c11(const char *cc_path, const char *c_source_path,
                        const char *output_bin_path, char *err_buf,
                        size_t err_buf_size);

int ward_exec_binary(const char *bin_path, int *out_exit_code);
int ward_exec_binary_args(const char *bin_path, const char *const *args,
                          size_t arg_count, int *out_exit_code);

int ward_driver_run(const WardOptions *opts, FILE *out_stream,
                    FILE *err_stream);

#endif /* WARD_DRIVER_H */
