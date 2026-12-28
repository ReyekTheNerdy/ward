#ifndef WARD_CODEGEN_C_H
#define WARD_CODEGEN_C_H

#include "ward/mir.h"

#include <stddef.h>

size_t codegen_c_module(const MirModule *mir, char *buf, size_t buf_size);

#endif /* WARD_CODEGEN_C_H */
