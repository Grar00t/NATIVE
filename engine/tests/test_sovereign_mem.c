/* Contract tests for sovereign_mem.h (Linux x86-64). The original test file
 * was lost with the Kaggle snapshot; these cases follow the header contract. */
#define _POSIX_C_SOURCE 200809L
#include "sovereign_mem.h"

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* The children below must die of the real SIGSEGV. ASan would catch it and exit
 * normally, so this binary leaves SEGV to the kernel. */
#if defined(__SANITIZE_ADDRESS__)
const char *__asan_default_options(void);
const char *__asan_default_options(void) { return "handle_segv=0"; }
#endif

static int failures;

#define EXPECT(cond, what) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, what); ++failures; } \
} while (0)

static control_arena_t control;
static data_arena_t data;

/* Run fn in a child; return the terminating signal, or 0 on normal exit. */
static int child_signal(void (*fn)(void))
{
    int status = 0;
    pid_t pid = fork();
    if (pid == 0) {
        fn();
        _exit(0);
    }
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return -1;
    return WIFSIGNALED(status) ? WTERMSIG(status) : 0;
}

static void write_sealed_control(void) { control.buffer[0] ^= 1U; }
static void read_sealed_control(void) { volatile unsigned char c = control.buffer[0]; (void)c; }
static void write_data(void) { data.buffer[0] ^= 1U; }

int main(void)
{
    void *a = NULL, *b = NULL, *c = NULL;
    const void *ro = NULL;
    static const char secret[] = "system-prompt";
    size_t used;

    /* Arguments and state before init. */
    EXPECT(sovereign_init(NULL, &data) == SOVEREIGN_INVALID_ARGUMENT, "init NULL control");
    EXPECT(data_arena_alloc(&data, 16, &a) == SOVEREIGN_INVALID_STATE, "alloc before init");
    EXPECT(a == NULL, "output cleared on failure");

    EXPECT(sovereign_init(&control, &data) == SOVEREIGN_OK, "init");
    EXPECT(sovereign_init(&control, &data) != SOVEREIGN_OK, "double init refused");

    /* Data arena: 64-byte alignment, disjoint spans, capacity, O(1) reset. */
    EXPECT(data_arena_alloc(&data, 1, &a) == SOVEREIGN_OK, "alloc 1");
    EXPECT(data_arena_alloc(&data, 100, &b) == SOVEREIGN_OK, "alloc 100");
    EXPECT(((uintptr_t)a % SOVEREIGN_ALLOCATION_ALIGNMENT) == 0, "a aligned 64");
    EXPECT(((uintptr_t)b % SOVEREIGN_ALLOCATION_ALIGNMENT) == 0, "b aligned 64");
    EXPECT((unsigned char *)b >= (unsigned char *)a + 1, "spans disjoint");
    EXPECT(data_arena_alloc(&data, 0, &c) == SOVEREIGN_OK && c == NULL, "zero-length returns NULL");
    used = data.offset;
    EXPECT(data_arena_alloc(&data, SOVEREIGN_DATA_CAPACITY, &c) == SOVEREIGN_CAPACITY_EXCEEDED, "over capacity");
    EXPECT(c == NULL && data.offset == used, "failed alloc leaves offset");
    EXPECT(data_arena_alloc(&data, SIZE_MAX, &c) != SOVEREIGN_OK, "SIZE_MAX refused");
    EXPECT(data_arena_reset(&data) == SOVEREIGN_OK && data.offset == 0, "reset rewinds");
    EXPECT(data_arena_alloc(&data, SOVEREIGN_DATA_CAPACITY, &c) == SOVEREIGN_OK, "full capacity after reset");
    EXPECT(data_arena_alloc(&data, 1, &a) == SOVEREIGN_CAPACITY_EXCEEDED, "exactly full");
    EXPECT(data_arena_reset(&data) == SOVEREIGN_OK, "reset again");
    EXPECT(child_signal(write_data) == 0, "data arena stays writable");

    /* Control arena: copy-in, seal, then reads succeed and writes fault. */
    EXPECT(control_arena_write(&control, secret, sizeof secret, &ro) == SOVEREIGN_OK, "control write");
    EXPECT(ro && memcmp(ro, secret, sizeof secret) == 0, "control bytes copied");
    EXPECT(control_arena_seal(&control) == SOVEREIGN_OK, "seal");
    EXPECT(control_arena_seal(&control) == SOVEREIGN_OK, "seal idempotent");
    EXPECT(control.state == SOVEREIGN_SEALED, "state sealed");
    EXPECT(control_arena_write(&control, secret, 1, &ro) == SOVEREIGN_INVALID_STATE, "write after seal refused");
    EXPECT(ro == NULL, "output cleared after refused write");
    EXPECT(child_signal(read_sealed_control) == 0, "sealed control readable");
    EXPECT(child_signal(write_sealed_control) == SIGSEGV, "sealed control write faults");

#ifdef SOVEREIGN_MEM_TESTING
    sovereign_test_reset_hooks();
#endif
    if (failures == 0) puts("NIYAH_SOVEREIGN_MEM=PASS");
    return failures == 0 ? 0 : 1;
}
