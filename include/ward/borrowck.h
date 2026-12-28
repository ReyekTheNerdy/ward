#ifndef WARD_BORROWCK_H
#define WARD_BORROWCK_H

#include "ward/diag.h"
#include "ward/mir.h"

#include <stdbool.h>

/* Run all bootstrap lexical borrow-checker passes on MIR (before drop
 * elaboration). Returns true if no borrow-checker errors were emitted. */
bool borrowck_check_module(const MirModule *mir, DiagBag *diags);

#endif /* WARD_BORROWCK_H */
