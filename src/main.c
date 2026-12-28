#include "ward/driver.h"

#include <stdio.h>

int main(int argc, char **argv) {
    WardOptions opts;
    char err_buf[512];

    if (!ward_parse_args(argc, (const char *const *)argv, &opts, err_buf,
                         sizeof(err_buf))) {
        fprintf(stderr, "error: %s\n", err_buf);
        return 1;
    }

    return ward_driver_run(&opts, stdout, stderr);
}
