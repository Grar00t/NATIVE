/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Ring 3 for the desktop kernel: a GDT with user segments and a TSS, the
 * syscall/sysret path, one page table per process, round-robin preemption on
 * the PIT, and faults in user code that end only the faulting process.
 *
 * Address space of every process: PML4 slot 0 is the kernel's identity map,
 * shared and supervisor-only (no U bit at any level), so user code cannot
 * read, write or run it. PML4 slot USER_PML4_SLOT holds the process's own
 * pages, the only ones with the U bit:
 *
 *   USER_CODE   code, read and execute only
 *   USER_DATA   one zeroed page, read and write, no execute
 *   USER_STACK  USER_STACK_PAGES zeroed pages under USER_STACK_TOP, no
 *               execute, with an unmapped guard page below them
 *
 * Nothing else in the slot is mapped; in particular USER_DATA + USER_HOLE_OFFSET
 * never is, which the test programs rely on.
 *
 * Entry: rip = USER_CODE, rsp = USER_STACK_TOP, rdi = USER_DATA, rsi = pid,
 * rflags = IF only. System calls: number in rax, arguments in rdi, rsi, rdx,
 * r10, r8, r9; result in rax (negative errno on failure); rcx and r11 are
 * clobbered as the syscall instruction defines.
 */
#ifndef HADEED_USER_MODE_H
#define HADEED_USER_MODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define USER_PML4_SLOT 1U
#define USER_BASE 0x0000008000000000ULL       /* the first address of PML4 slot 1 */
#define USER_SPAN 0x200000ULL                 /* one page table: 2 MiB */
#define USER_CODE (USER_BASE + 0x10000ULL)
#define USER_CODE_PAGES 4U
#define USER_DATA (USER_BASE + 0x20000ULL)
#define USER_HOLE_OFFSET 0x10000ULL
#define USER_STACK_TOP (USER_BASE + 0x100000ULL)
#define USER_STACK_PAGES 4U
#define USER_PROCESS_MAX 16U
#define USER_OUTPUT_MAX 128U
#define USER_WRITE_MAX 4096U

enum user_syscall_number {
    SYS_EXIT = 0,     /* exit(code): ends the process */
    SYS_WRITE = 1,    /* write(buffer, length): appends to the process output */
    SYS_YIELD = 2,    /* yield(): lets the next process run */
    SYS_GETPID = 3,   /* getpid() */
    SYS_UPTIME = 4,   /* uptime(): milliseconds since boot */
};

#define USER_EFAULT 14
#define USER_EINVAL 22
#define USER_ENOSYS 38

typedef enum {
    USER_FREE,
    USER_READY,
    USER_EXITED,
    USER_KILLED,      /* a CPU exception in user code */
    USER_TIMED_OUT,   /* still running when the run's time ran out */
} user_state_t;

typedef struct {
    bool nx, smep, smap, sse, xsave;
} user_features_t;

/* Every bit of CPU state of a process outside the kernel, in the order the
 * entry code pushes it; the last five words are an iretq frame. */
struct user_regs {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8, rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t rip, cs, rflags, rsp, ss;
};

typedef struct {
    /* 64-byte aligned XSAVE area: 512 B legacy x87/SSE + 64 B header + 256 B YMM_Hi128. */
    uint8_t fx[832] __attribute__((aligned(64)));
    struct user_regs regs;
    user_state_t state;
    uint32_t pid;
    uint64_t pml4, pdpt, pd, pt;                   /* physical addresses */
    uint64_t pages[USER_CODE_PAGES + 1U + USER_STACK_PAGES];
    uint32_t page_count;
    uint64_t exit_code;
    uint32_t fault_vector;
    uint64_t fault_error, fault_address, fault_rip;
    uint32_t preemptions, syscalls;
    char output[USER_OUTPUT_MAX];
    uint32_t output_len;
} user_process_t;

/* Loads the GDT and TSS, enables syscall, NX, SMEP and SMAP where the CPU
 * has them, and routes exceptions and the timer from ring 3 here. Needs the
 * IDT installed and the page allocator ready. 0 on success. */
int user_init(void);
const user_features_t *user_features(void);

/* Builds a process from a flat program image. 0 on success. */
int user_spawn(user_process_t *p, const uint8_t *image, uint32_t len, uint32_t pid);
/* Runs every ready process in procs until all have ended or budget_ms has
 * passed, then frees their pages. Needs interrupts on. 0 when the run
 * started; the outcome is in each process. */
int user_run(user_process_t *procs, uint32_t count, uint32_t budget_ms);
const char *user_state_name(user_state_t s);

/* Runs the built-in ring 3 programs and checks each outcome, printing one
 * line per program through print. 0 when all match. */
int user_self_test(void (*print)(const char *line));

/* Cooperative/context-switched threads layered onto user_mode's context
 * switcher (used by Win32 CreateThread / WaitForSingleObject). */
#define KERNEL_THREAD_MAX 16U
typedef uint32_t (*kernel_thread_fn_t)(uint64_t entry, uint64_t param);

void kernel_thread_reset(void);
int kernel_thread_spawn(kernel_thread_fn_t trampoline, uint64_t entry, uint64_t param,
                        void *stack_base, size_t stack_bytes, uint32_t *out_tid);
int kernel_thread_join(uint32_t tid, uint32_t timeout_ms, uint32_t *out_exit_code);
void kernel_thread_yield(void);
void kernel_thread_exit(uint32_t exit_code);
uint32_t kernel_thread_current_id(void);
int kernel_thread_get_exit_code(uint32_t tid, uint32_t *out_code);

#endif
