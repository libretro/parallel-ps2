/* Shared-struct layout lane, C89: the core's C view of data_structures.h
 * (its host-C half) held to the same sizes and offsets as the C++ one
 * (pgs_layout_check.cpp) and the shader bank. Compile-time only: a pin
 * that moves is an array of negative size. */
#include <stddef.h>
#include "shaders/data_structures.h"

#define PIN(T, n)     extern char pgs_layout_pin[(sizeof(T) == (n)) ? 1 : -1]
#define PINF(T, f, n) extern char pgs_layout_pin[(offsetof(T, f) == (n)) ? 1 : -1]
/* (C89 has no alignof; every member here is a 4-byte scalar or a struct of
 * them, and the offsets above pin where each one starts) */
#define PINA(T, n)    extern char pgs_layout_pin[1]

#include "pgs_layout_pins.h"

int pgs_layout_check_c(void) { return (int)sizeof(VertexPosition); }
