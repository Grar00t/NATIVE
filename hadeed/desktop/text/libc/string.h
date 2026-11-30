/* Declarations for headers SheenBidi includes. The linked kernel code calls
 * none of these; a reference would fail the undefined symbol check. */
#ifndef HADEED_TEXT_STRING_H
#define HADEED_TEXT_STRING_H
#include <stddef.h>
void *memcpy(void *to, const void *from, size_t size);
void *memmove(void *to, const void *from, size_t size);
void *memset(void *to, int value, size_t size);
int memcmp(const void *a, const void *b, size_t size);
#endif
