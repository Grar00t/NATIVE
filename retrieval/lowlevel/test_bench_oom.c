#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

int bench_isect_main(int argc, char **argv);
static unsigned fail_at, calls, live;
static void *allocated[3];

void *bench_test_malloc(size_t size) {
    void *ptr;
    if (++calls == fail_at) return NULL;
    ptr = malloc(size);
    if (ptr && calls <= 3) {
        allocated[calls - 1] = ptr;
        ++live;
    }
    return ptr;
}

void bench_test_free(void *ptr) {
    for (unsigned i = 0; ptr && i < 3; ++i) {
        if (allocated[i] == ptr) {
            allocated[i] = NULL;
            --live;
            break;
        }
    }
    free(ptr);
}

int main(void) {
    char name[] = "bench_isect";
    char scalar[] = "scalar";
    char *argv[] = {name, scalar, NULL};
    for (fail_at = 1; fail_at <= 3; ++fail_at) {
        calls = live = 0;
        int rc = bench_isect_main(2, argv);
        if (rc != 1 || calls != 3 || live != 0) {
            fprintf(stderr, "benchmark OOM case %u: rc=%d calls=%u live=%u\n",
                    fail_at, rc, calls, live);
            return 1;
        }
    }
    puts("BENCH_ISECT_OOM=PASS allocation_failures=3");
    return 0;
}
