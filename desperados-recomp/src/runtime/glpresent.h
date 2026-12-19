/* glpresent.c: Desperados' picture scaled and colored as pcrecomp's presenter does. */
#pragma once
#include "native32.h"

void glp_load_settings(const char* dir);           /* the ini in dir; after glp_arg */
int glp_arg(int argc, char** argv, int* i);        /* --scale, --look, --resolution */
extern native32_shim_t glp_shims[];
extern const int glp_nshims;
