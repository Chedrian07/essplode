#pragma once
#include <stddef.h>
void *sf_realloc_fail(void *p, size_t n); // defined in check_guest.c; fails while sf_fail_realloc is set
