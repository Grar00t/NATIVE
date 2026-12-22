#include <stddef.h>
#include <stdint.h>

extern void *malloc(size_t size);
extern void  free(void *ptr);

#define NK_ASSERT(expr) ((void)(expr))
#define NK_INCLUDE_FIXED_TYPES
#define NK_INCLUDE_DEFAULT_ALLOCATOR
#define NK_IMPLEMENTATION
#include "nuklear.h"
