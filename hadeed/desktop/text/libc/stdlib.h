/* Declarations SheenBidi needs in the freestanding kernel build. The three
 * names are renamed to the text arena by the build rule. */
#ifndef HADEED_TEXT_STDLIB_H
#define HADEED_TEXT_STDLIB_H
#include <stddef.h>
void *malloc(size_t size);
void *realloc(void *pointer, size_t size);
void free(void *pointer);
void qsort(void *base, size_t count, size_t size, int (*compare)(const void *, const void *));
#endif
