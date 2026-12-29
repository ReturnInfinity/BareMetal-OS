// Minimal C-to-x86-64 flat-binary compiler for BareMetal OS.
#ifndef COMPILER_H
#define COMPILER_H

#include "../common/baremetal.h"

// Compile C source to a flat BareMetal .app binary in `output`.
// Returns 0 on success, non-zero on error (message written to `error`).
int cc_compile(const char *source, u64 source_len,
               u8 *output, u64 output_capacity, u64 *output_len,
               char *error, u64 error_capacity);

#endif
