/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE.
 *
 * Ring 3 processes for the desktop kernel; see user_mode.h. One CPU, one
 * kernel stack for every entry from ring 3: a process's state lives in its
 * user_process_t, never on that stack, so a switch just discards the stack
 * and loads the next process. */
#include "user_mode.h"

#include "memory.h"

/* ---- Segments. Kernel CS 0x18 and SS 0x20 keep the selectors the IDT and
 * stage1 use. sysret takes user SS from STAR base + 8 and CS from base + 16. */
#define SEL_KERNEL_CODE 0x18U
#define SEL_SYSRET_BASE 0x28U
#define SEL_USER_DATA 0x30U
#define SEL_USER_CODE 0x38U
#define SEL_TSS 0x40U
#define RPL_USER 3U
#define GDT_WORDS 10U         /* null, five segments, an unused slot, a 16-byte TSS */

#define SEG_PRESENT 0x80U
#define SEG_DPL3 0x60U
#define SEG_CODE_DATA 0x10U
#define SEG_EXEC 0x08U
#define SEG_RW 0x02U
#define SEG_FLAGS_32 0xCU     /* 4 KiB granularity, 32-bit default size */
#define SEG_FLAGS_64 0xAU     /* 4 KiB granularity, long mode code */
#define TSS_TYPE_AVAILABLE 0x89U

/* ---- Registers. */
#define MSR_EFER 0xC0000080U
#define MSR_STAR 0xC0000081U
#define MSR_LSTAR 0xC0000082U
#define MSR_SFMASK 0xC0000084U
#define MSR_GS_BASE 0xC0000101U
#define MSR_KERNEL_GS_BASE 0xC0000102U
#define EFER_SCE (1ULL << 0)
#define EFER_NXE (1ULL << 11)
#define CR4_OSFXSR (1ULL << 9)
#define CR4_OSXSAVE (1ULL << 18)
#define CR4_SMEP (1ULL << 20)
#define CR4_SMAP (1ULL << 21)
#define XSAVE_RFBM_AVX 0x7U /* x87 | SSE | AVX YMM_Hi128 */
#define XSAVE_HEADER_OFF 512U
#define XSAVE_AVX_OFFSET 576U
#define XSAVE_AVX_SIZE 256U
#define RFLAGS_TF (1ULL << 8)
#define RFLAGS_IF (1ULL << 9)
#define RFLAGS_DF (1ULL << 10)
#define RFLAGS_AC (1ULL << 18)
#define RFLAGS_FIXED (1ULL << 1)
/* Flags a process may keep: the arithmetic ones (CF PF AF ZF SF OF). */
#define RFLAGS_USER_KEEP 0x8D5ULL
#define CPUID_EXT_SYSCALL (1U << 11)
#define CPUID_EXT_NX (1U << 20)
#define CPUID7_SMEP (1U << 7)
#define CPUID7_SMAP (1U << 20)

/* ---- Paging. */
#define PTE_PRESENT 0x1ULL
#define PTE_WRITE 0x2ULL
#define PTE_USER 0x4ULL
#define PTE_NX (1ULL << 63)
#define PTE_ADDRESS 0x000FFFFFFFFFF000ULL
#define TABLE_ENTRIES 512U
#define PAGE_BYTES 4096U
#define PAGE_SHIFT 12U
#define VECTOR_PAGE_FAULT 14U
#define VECTOR_TIMER 32U
#define USER_GATES 33U

#define MS_PER_TICK 10U
#define USER_SLICE_TICKS 2U   /* 20 ms at the 100 Hz PIT */
#define USER_KERNEL_STACK 16384U
#define FX_FCW 0              /* fxsave image: x87 control word */
#define FX_MXCSR 24           /* fxsave image: SSE control and status */
#define FCW_DEFAULT 0x037FU
#define MXCSR_DEFAULT 0x1F80U

_Static_assert((USER_BASE >> 39) == USER_PML4_SLOT, "USER_BASE is the start of the user PML4 slot");
_Static_assert(USER_STACK_TOP - USER_STACK_PAGES * PAGE_BYTES - PAGE_BYTES > USER_DATA + USER_HOLE_OFFSET,
               "the hole above the data page is below the stack guard");
_Static_assert(USER_DATA + USER_HOLE_OFFSET >= USER_CODE + USER_CODE_PAGES * PAGE_BYTES &&
               USER_DATA >= USER_CODE + USER_CODE_PAGES * PAGE_BYTES, "user regions do not overlap");
_Static_assert(USER_STACK_TOP <= USER_BASE + USER_SPAN, "the stack fits the page table");
_Static_assert(__builtin_offsetof(user_process_t, fx) % 64 == 0, "xsave image alignment");
_Static_assert(sizeof(((user_process_t *)0)->fx) == XSAVE_AVX_OFFSET + XSAVE_AVX_SIZE, "xsave avx area size");

struct __attribute__((packed)) tss64 {
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iopb;
};
_Static_assert(sizeof(struct tss64) == 104, "64-bit TSS size");

struct __attribute__((packed)) table_pointer {
    uint16_t limit;
    uint64_t base;
};

struct __attribute__((packed)) idt_gate {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t zero;
};
_Static_assert(sizeof(struct idt_gate) == 16, "long mode gate size");

/* Read by user_entry.asm through GS; offsets fixed there. */
struct user_percpu {
    uint64_t kernel_rsp;
    uint64_t user_rsp;
    uint64_t user_cs;
    uint64_t user_ss;
};
_Static_assert(__builtin_offsetof(struct user_percpu, user_ss) == 24, "user_entry.asm offsets");

struct user_trap_frame {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8, rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector, error;
    uint64_t rip, cs, rflags, rsp, ss;
};

struct user_kernel_context {
    uint64_t rbx, rbp, r12, r13, r14, r15, rsp, rip;
};

_Static_assert(__builtin_offsetof(struct user_regs, rip) == 120, "user_entry.asm REGS_RIP");
_Static_assert(__builtin_offsetof(struct user_regs, rflags) == 136, "user_entry.asm REGS_RFLAGS");
_Static_assert(__builtin_offsetof(struct user_regs, rsp) == 144, "user_entry.asm REGS_RSP");

extern void syscall_entry(void);
extern void (*const user_gate_table[USER_GATES])(void);
__attribute__((noreturn)) void user_resume(const struct user_regs *regs);
__attribute__((returns_twice)) int user_context_save(struct user_kernel_context *ctx);
__attribute__((noreturn)) void user_context_resume(struct user_kernel_context *ctx);
void user_syscall(struct user_regs *frame);
__attribute__((noreturn)) void user_trap(struct user_trap_frame *frame);

/* The kernel's timer handler in kernel/idt.c: counts the tick, sends EOI. */
struct trap_frame;
void isr_dispatch(u64 vector, struct trap_frame *frame);
extern volatile u64 g_ticks;

static uint64_t gdt[GDT_WORDS] __attribute__((aligned(16)));
static struct tss64 tss __attribute__((aligned(16)));
struct user_percpu user_percpu __attribute__((aligned(16)));
static uint8_t kernel_stack[USER_KERNEL_STACK] __attribute__((aligned(16)));
static user_features_t features;
static bool ready;

/* State of one user_run; statics, because user_run returns twice. */
static user_process_t *run_procs;
static uint32_t run_count;
static user_process_t *current;
static struct user_kernel_context launcher;
static uint64_t launcher_cr3, launcher_gs, launcher_kernel_gs, launcher_rflags;
static uint64_t run_deadline, slice_start;

/* ------------------------------------------------------------ CPU access */

static inline uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return (uint64_t)hi << 32 | lo;
}

static inline void wrmsr(uint32_t msr, uint64_t v)
{
    __asm__ volatile ("wrmsr" : : "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)) : "memory");
}

static inline uint64_t read_cr(int which)
{
    uint64_t v = 0;
    if (which == 2) __asm__ volatile ("mov %%cr2, %0" : "=r"(v));
    else if (which == 3) __asm__ volatile ("mov %%cr3, %0" : "=r"(v));
    else __asm__ volatile ("mov %%cr4, %0" : "=r"(v));
    return v;
}

static inline void write_cr3(uint64_t v) { __asm__ volatile ("mov %0, %%cr3" : : "r"(v) : "memory"); }
static inline void write_cr4(uint64_t v) { __asm__ volatile ("mov %0, %%cr4" : : "r"(v) : "memory"); }

static inline void cpuid(uint32_t leaf, uint32_t sub, uint32_t r[4])
{
    __asm__ volatile ("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(sub));
}

static inline uint64_t read_rflags(void)
{
    uint64_t f;
    __asm__ volatile ("pushfq; popq %0" : "=r"(f));
    return f;
}

static bool xsave_avx_active(void)
{
    if ((read_cr(4) & CR4_OSXSAVE) == 0ULL) return false;
    uint32_t xlo = 0U, xhi = 0U;
    __asm__ volatile ("xgetbv" : "=a"(xlo), "=d"(xhi) : "c"(0U));
    (void)xhi;
    if ((xlo & XSAVE_RFBM_AVX) != XSAVE_RFBM_AVX) return false;
    uint32_t r[4];
    cpuid(0U, 0U, r);
    if (r[0] < 0xDU) return false;
    cpuid(0xDU, 2U, r);
    /* Verify YMM_Hi128 architectural offset/size fits our 832-byte buffer. */
    return r[0] == XSAVE_AVX_SIZE && r[1] == XSAVE_AVX_OFFSET;
}

static void fx_save(user_process_t *p)
{
    if (features.xsave) {
        const uint32_t lo = XSAVE_RFBM_AVX, hi = 0U;
        __asm__ volatile ("xsave64 %0" : "=m"(p->fx) : "a"(lo), "d"(hi) : "memory");
    } else if (features.sse) {
        __asm__ volatile ("fxsave64 %0" : "=m"(p->fx) : : "memory");
    }
}

static void fx_load(const user_process_t *p)
{
    if (features.xsave) {
        const uint32_t lo = XSAVE_RFBM_AVX, hi = 0U;
        __asm__ volatile ("xrstor64 %0" : : "m"(p->fx), "a"(lo), "d"(hi) : "memory");
    } else if (features.sse) {
        __asm__ volatile ("fxrstor64 %0" : : "m"(p->fx) : "memory");
    }
}

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }

/* ------------------------------------------------------------- set-up */

static uint64_t segment(uint8_t access, uint8_t flags)
{
    return 0xFFFFULL | 0xFULL << 48 | (uint64_t)access << 40 | (uint64_t)flags << 52;
}

static void install_gate(unsigned vector, void (*handler)(void))
{
    struct table_pointer idtr;
    __asm__ volatile ("sidt %0" : "=m"(idtr));
    struct idt_gate *gate = (struct idt_gate *)(uintptr_t)idtr.base + vector;
    const uint64_t a = (uint64_t)(uintptr_t)handler;
    gate->offset_low = (uint16_t)a;
    gate->offset_mid = (uint16_t)(a >> 16);
    gate->offset_high = (uint32_t)(a >> 32);
}

int user_init(void)
{
    uint32_t r[4];
    cpuid(0x80000000U, 0, r);
    const uint32_t max_ext = r[0];
    if (max_ext < 0x80000001U) return -1;
    cpuid(0x80000001U, 0, r);
    if (!(r[3] & CPUID_EXT_SYSCALL)) return -1;
    features.nx = (r[3] & CPUID_EXT_NX) != 0;
    cpuid(0, 0, r);
    if (r[0] >= 7U) {
        cpuid(7, 0, r);
        features.smep = (r[1] & CPUID7_SMEP) != 0;
        features.smap = (r[1] & CPUID7_SMAP) != 0;
    }
    uint64_t cr4 = read_cr(4);
    features.sse = (cr4 & CR4_OSFXSR) != 0;
    features.xsave = xsave_avx_active();

    /* The user slot must be free in the kernel's own tables. */
    const uint64_t *kernel_pml4 = (const uint64_t *)(uintptr_t)(read_cr(3) & PTE_ADDRESS);
    if (kernel_pml4[USER_PML4_SLOT] & PTE_PRESENT) return -2;
    for (unsigned i = 0; i < TABLE_ENTRIES; ++i)
        if (kernel_pml4[i] & PTE_USER) return -3;

    /* The first five entries repeat stage1's, so live selectors stay valid. */
    gdt[0] = 0;
    gdt[1] = segment(SEG_PRESENT | SEG_CODE_DATA | SEG_EXEC | SEG_RW, SEG_FLAGS_32);
    gdt[2] = segment(SEG_PRESENT | SEG_CODE_DATA | SEG_RW, SEG_FLAGS_32);
    gdt[3] = segment(SEG_PRESENT | SEG_CODE_DATA | SEG_EXEC | SEG_RW, SEG_FLAGS_64);
    gdt[4] = segment(SEG_PRESENT | SEG_CODE_DATA | SEG_RW, SEG_FLAGS_32);
    gdt[5] = 0;   /* SEL_SYSRET_BASE: the 32-bit user code sysretl would use; never loaded */
    gdt[6] = segment(SEG_PRESENT | SEG_DPL3 | SEG_CODE_DATA | SEG_RW, SEG_FLAGS_32);
    gdt[7] = segment(SEG_PRESENT | SEG_DPL3 | SEG_CODE_DATA | SEG_EXEC | SEG_RW, SEG_FLAGS_64);
    const uint64_t base = (uint64_t)(uintptr_t)&tss;
    const uint64_t limit = sizeof tss - 1U;
    tss.iopb = (uint16_t)sizeof tss;   /* no I/O bitmap: every port faults at CPL 3 */
    tss.rsp[0] = (uint64_t)(uintptr_t)(kernel_stack + sizeof kernel_stack);
    gdt[8] = (limit & 0xFFFFULL) | (base & 0xFFFFFFULL) << 16 | (uint64_t)TSS_TYPE_AVAILABLE << 40 |
             ((limit >> 16) & 0xFULL) << 48 | ((base >> 24) & 0xFFULL) << 56;
    gdt[9] = base >> 32;
    const struct table_pointer gdtr = {(uint16_t)(sizeof gdt - 1U), (uint64_t)(uintptr_t)gdt};
    __asm__ volatile ("lgdt %0" : : "m"(gdtr) : "memory");
    __asm__ volatile ("ltr %w0" : : "r"((uint16_t)SEL_TSS) : "memory");

    user_percpu.kernel_rsp = tss.rsp[0];
    user_percpu.user_cs = SEL_USER_CODE | RPL_USER;
    user_percpu.user_ss = SEL_USER_DATA | RPL_USER;
    wrmsr(MSR_STAR, (uint64_t)SEL_SYSRET_BASE << 48 | (uint64_t)SEL_KERNEL_CODE << 32);
    wrmsr(MSR_LSTAR, (uint64_t)(uintptr_t)syscall_entry);
    wrmsr(MSR_SFMASK, RFLAGS_IF | RFLAGS_DF | RFLAGS_TF | RFLAGS_AC);
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_SCE | (features.nx ? EFER_NXE : 0ULL));
    if (features.smep) cr4 |= CR4_SMEP;
    if (features.smap) cr4 |= CR4_SMAP;
    write_cr4(cr4);

    for (unsigned v = 0; v < USER_GATES; ++v) install_gate(v, user_gate_table[v]);
    ready = true;
    return 0;
}

const user_features_t *user_features(void)
{
    return &features;
}

/* ------------------------------------------------------- address spaces */

static uint64_t zeroed_page(void)
{
    const uint64_t phys = page_alloc(0U);
    if (phys) {
        volatile uint8_t *b = (volatile uint8_t *)(uintptr_t)phys;
        for (unsigned i = 0; i < PAGE_BYTES; ++i) b[i] = 0;
    }
    return phys;
}

static void free_process_pages(user_process_t *p)
{
    for (uint32_t i = 0; i < p->page_count; ++i) page_free(p->pages[i], 0U);
    const uint64_t tables[4] = {p->pt, p->pd, p->pdpt, p->pml4};
    for (unsigned i = 0; i < 4U; ++i)
        if (tables[i]) page_free(tables[i], 0U);
    p->page_count = 0;
    p->pml4 = p->pdpt = p->pd = p->pt = 0;
}


static int user_protect_page(user_process_t *p,
                             uint64_t va, int write, int execute)
{
    if (!p || !p->pt || !features.nx)
        return -1;

    if (write && execute)
        return -1;

    if (va < USER_BASE ||
        va >= USER_BASE + USER_SPAN ||
        ((va - USER_BASE) & (PAGE_BYTES - 1U)))
        return -1;

    uint64_t *pt = (uint64_t *)(uintptr_t)p->pt;
    const uint64_t index = (va - USER_BASE) >> PAGE_SHIFT;
    const uint64_t old = pt[index];

    if ((old & (PTE_PRESENT | PTE_USER)) !=
        (PTE_PRESENT | PTE_USER))
        return -1;

    uint64_t next = old & ~(PTE_WRITE | PTE_NX);

    if (write)
        next |= PTE_WRITE;

    if (!execute)
        next |= PTE_NX;

    pt[index] = next;

    /*
     * No remote shootdown is needed for an inactive process.
     * Reject changes to the currently running address space.
     */
    if (current == p)
        __asm__ volatile ("invlpg (%0)" : : "r" (va) : "memory");

    return 0;
}

static int map_user(user_process_t *p, uint64_t va, uint64_t flags, uint64_t *phys_out)
{
    if (!p || !p->pt || !features.nx) return -1;
    if (va < USER_BASE || va >= USER_BASE + USER_SPAN ||
        ((va - USER_BASE) & (PAGE_BYTES - 1U))) return -1;
    if ((flags & PTE_WRITE) && !(flags & PTE_NX)) return -1;
    if (p->page_count >= sizeof p->pages / sizeof p->pages[0]) return -1;
    uint64_t *pt = (uint64_t *)(uintptr_t)p->pt;
    if (pt[(va - USER_BASE) >> PAGE_SHIFT] & PTE_PRESENT) return -1;
    const uint64_t phys = zeroed_page();
    if (!phys) return -1;
    p->pages[p->page_count++] = phys;
    pt[(va - USER_BASE) >> PAGE_SHIFT] =
        phys | flags | PTE_PRESENT | PTE_USER;
    if (phys_out) *phys_out = phys;
    return 0;
}

static bool user_range_ok(const user_process_t *p,
                          uint64_t addr, uint64_t len);
static bool user_range_writable(const user_process_t *p,
                                uint64_t addr, uint64_t len);


static int user_page_security_test(user_process_t *p, uint32_t len)
{
    /* Reject RWX and unmapped page protection requests. */
    if (user_protect_page(p, USER_CODE, 1, 1) == 0 ||
        user_protect_page(p, USER_BASE, 0, 1) == 0) {
        return -1;
    }


    /* Validate every mapped code page and reject invalid user ranges. */
    for (uint32_t at = 0; at < len; at += PAGE_BYTES) {
        const uint64_t va = USER_CODE + at;
        if (!user_range_ok(p, va, 1U) ||
            user_range_writable(p, va, 1U)) {
            free_process_pages(p);
            return -1;
        }
    }

    if (user_range_ok(p, 0ULL, 1U) ||
        user_range_ok(p, UINT64_MAX, 2U) ||
        user_range_ok(p, USER_BASE + USER_SPAN - 1U, 2U) ||
        user_range_ok(p, USER_DATA + PAGE_BYTES - 1U, 2U) ||
        user_range_writable(p, USER_CODE, 1U)) {
        return -1;
    }


    return 0;
}

int user_spawn(user_process_t *p, const uint8_t *image, uint32_t len, uint32_t pid)
{
    if (!ready || !p || !image || len == 0 || len > USER_CODE_PAGES * PAGE_BYTES) return -1;
    volatile uint8_t *clear = (volatile uint8_t *)p;
    for (uint32_t i = 0; i < sizeof *p; ++i) clear[i] = 0;
    p->pml4 = zeroed_page();
    p->pdpt = zeroed_page();
    p->pd = zeroed_page();
    p->pt = zeroed_page();
    if (!p->pml4 || !p->pdpt || !p->pd || !p->pt) { free_process_pages(p); return -1; }
    /* The kernel half: every entry of the live PML4 but the user slot. */
    const uint64_t *kernel_pml4 = (const uint64_t *)(uintptr_t)(read_cr(3) & PTE_ADDRESS);
    uint64_t *pml4 = (uint64_t *)(uintptr_t)p->pml4;
    for (unsigned i = 0; i < TABLE_ENTRIES; ++i)
        if (i != USER_PML4_SLOT) pml4[i] = kernel_pml4[i];
    pml4[USER_PML4_SLOT] = p->pdpt | PTE_PRESENT | PTE_WRITE | PTE_USER;
    ((uint64_t *)(uintptr_t)p->pdpt)[0] = p->pd | PTE_PRESENT | PTE_WRITE | PTE_USER;
    ((uint64_t *)(uintptr_t)p->pd)[0] = p->pt | PTE_PRESENT | PTE_WRITE | PTE_USER;

    const uint64_t nx = features.nx ? PTE_NX : 0ULL;
    for (uint32_t at = 0; at < len; at += PAGE_BYTES) {
        uint64_t phys;
        if (map_user(p, USER_CODE + at, 0ULL, &phys) != 0) { free_process_pages(p); return -1; }
        uint8_t *dst = (uint8_t *)(uintptr_t)phys;
        for (uint32_t i = 0; i < PAGE_BYTES && at + i < len; ++i) dst[i] = image[at + i];
    }
    if (map_user(p, USER_DATA, PTE_WRITE | nx, NULL) != 0) { free_process_pages(p); return -1; }
    for (uint32_t i = 1; i <= USER_STACK_PAGES; ++i)
        if (map_user(p, USER_STACK_TOP - i * PAGE_BYTES, PTE_WRITE | nx, NULL) != 0) {
            free_process_pages(p);
            return -1;
        }

    if (!user_range_writable(p, USER_DATA, PAGE_BYTES) ||
        !user_range_ok(p, USER_CODE, len) ||
        user_protect_page(p, USER_CODE, 0, 1) != 0) {
        free_process_pages(p);
        return -1;
    }


    /*
     * Validate page permissions before entering Ring 3.
     * Code must be RX, data and stack RW/NX.
     */
    if (!user_range_ok(p, USER_CODE, len) ||
        user_range_writable(p, USER_CODE, len) ||
        !user_range_writable(p, USER_DATA, PAGE_BYTES) ||
        !user_range_writable(p, USER_STACK_TOP - PAGE_BYTES,
                             PAGE_BYTES) ||
        user_range_ok(p, USER_STACK_TOP -
                      (USER_STACK_PAGES + 1U) * PAGE_BYTES,
                      PAGE_BYTES)) {
        free_process_pages(p);
        return -1;
    }

    if (user_page_security_test(p, len) != 0) {
        free_process_pages(p);
        return -1;
    }

    for (uint32_t i = 0; i < sizeof p->fx; ++i) p->fx[i] = 0;
    put16(p->fx + FX_FCW, FCW_DEFAULT);
    put32(p->fx + FX_MXCSR, MXCSR_DEFAULT);
    /* XSTATE_BV = x87|SSE (0x3); AVX bit 2 stays 0 so xrstor64 initializes
     * YMM_Hi128 to all zeros on process entry (no kernel/sibling YMM leak). */
    put32(p->fx + XSAVE_HEADER_OFF, 0x3U);
    p->regs.rip = USER_CODE;
    p->regs.cs = SEL_USER_CODE | RPL_USER;
    p->regs.rflags = RFLAGS_IF | RFLAGS_FIXED;
    p->regs.rsp = USER_STACK_TOP;
    p->regs.ss = SEL_USER_DATA | RPL_USER;
    p->regs.rdi = USER_DATA;
    p->regs.rsi = pid;
    p->pid = pid;
    p->state = USER_READY;
    return 0;
}

/* --------------------------------------------------------------- running */

static bool canonical(uint64_t a)
{
    return a < 0x0000800000000000ULL || a >= 0xFFFF800000000000ULL;
}

__attribute__((noreturn)) static void finish_run(void)
{
    write_cr3(launcher_cr3);
    wrmsr(MSR_GS_BASE, launcher_gs);
    wrmsr(MSR_KERNEL_GS_BASE, launcher_kernel_gs);
    current = NULL;
    user_context_resume(&launcher);
}

__attribute__((noreturn)) static void run_process(user_process_t *p)
{
    if (current != p) slice_start = g_ticks;   /* a new slice only on a switch */
    current = p;
    tss.rsp[0] = (uint64_t)(uintptr_t)(kernel_stack + sizeof kernel_stack);
    user_percpu.kernel_rsp = tss.rsp[0];
    fx_load(p);
    write_cr3(p->pml4);
    wrmsr(MSR_GS_BASE, 0);
    wrmsr(MSR_KERNEL_GS_BASE, (uint64_t)(uintptr_t)&user_percpu);
    p->regs.rflags = (p->regs.rflags & RFLAGS_USER_KEEP) | RFLAGS_IF | RFLAGS_FIXED;
    p->regs.cs = SEL_USER_CODE | RPL_USER;
    p->regs.ss = SEL_USER_DATA | RPL_USER;
    user_resume(&p->regs);
}

/* The next ready process after the given one, round robin, or NULL. */
static user_process_t *next_ready(const user_process_t *after)
{
    const uint32_t start = after ? (uint32_t)(after - run_procs) + 1U : 0U;
    for (uint32_t k = 0; k < run_count; ++k) {
        user_process_t *p = &run_procs[(start + k) % run_count];
        if (p->state == USER_READY) return p;
    }
    return NULL;
}

__attribute__((noreturn)) static void schedule_after(const user_process_t *after)
{
    user_process_t *next = next_ready(after);
    if (next) run_process(next);
    finish_run();
}

/* Ends p and frees its memory; the tables are freed on the kernel's CR3. */
__attribute__((noreturn)) static void end_process(user_process_t *p, user_state_t state)
{
    write_cr3(launcher_cr3);
    p->state = state;
    free_process_pages(p);
    schedule_after(p);
}

__attribute__((noreturn)) static void time_out_all(void)
{
    write_cr3(launcher_cr3);
    for (uint32_t i = 0; i < run_count; ++i)
        if (run_procs[i].state == USER_READY) {
            run_procs[i].state = USER_TIMED_OUT;
            free_process_pages(&run_procs[i]);
        }
    finish_run();
}

int user_run(user_process_t *procs, uint32_t count, uint32_t budget_ms)
{
    if (!ready || !procs || count == 0 || count > USER_PROCESS_MAX || current) return -1;
    run_procs = procs;
    run_count = count;
    launcher_rflags = read_rflags();
    __asm__ volatile ("cli" : : : "memory");
    /* SSE / XSAVE may have been enabled since user_init (SMP / Win32 paths). */
    features.sse = (read_cr(4) & CR4_OSFXSR) != 0;
    features.xsave = xsave_avx_active();
    launcher_cr3 = read_cr(3);
    launcher_gs = rdmsr(MSR_GS_BASE);
    launcher_kernel_gs = rdmsr(MSR_KERNEL_GS_BASE);
    run_deadline = g_ticks + (budget_ms + MS_PER_TICK - 1U) / MS_PER_TICK;
    if (user_context_save(&launcher) == 0) schedule_after(NULL);
    if (launcher_rflags & RFLAGS_IF) __asm__ volatile ("sti" : : : "memory");
    return 0;
}

/* --------------------------------------------------------- system calls */

/* True when [addr, addr + len) lies in the user slot and every page of it
 * is mapped for user access. */

static bool user_range_ok(const user_process_t *p,
                          uint64_t addr, uint64_t len)
{
    if (!p || !p->pt)
        return false;

    if (len == 0)
        return true;

    if (addr < USER_BASE || addr >= USER_BASE + USER_SPAN)
        return false;

    if (len > USER_BASE + USER_SPAN - addr)
        return false;

    const uint64_t first = (addr - USER_BASE) >> PAGE_SHIFT;
    const uint64_t last =
        (addr - USER_BASE + len - 1U) >> PAGE_SHIFT;

    const uint64_t *pt =
        (const uint64_t *)(uintptr_t)p->pt;

    for (uint64_t page = first; page <= last; ++page) {
        const uint64_t entry = pt[page];

        if ((entry & (PTE_PRESENT | PTE_USER)) !=
            (PTE_PRESENT | PTE_USER))
            return false;
    }

    return true;
}

static bool user_range_writable(const user_process_t *p,
                                uint64_t addr, uint64_t len)
{
    if (!user_range_ok(p, addr, len))
        return false;

    if (!len)
        return true;

    const uint64_t first = (addr - USER_BASE) >> PAGE_SHIFT;
    const uint64_t last =
        (addr - USER_BASE + len - 1U) >> PAGE_SHIFT;

    const uint64_t *pt =
        (const uint64_t *)(uintptr_t)p->pt;

    for (uint64_t page = first; page <= last; ++page)
        if (!(pt[page] & PTE_WRITE))
            return false;

    return true;
}

static int64_t sys_write(user_process_t *p, uint64_t addr, uint64_t len)
{
    if (len > USER_WRITE_MAX) return -USER_EINVAL;
    if (!user_range_ok(p, addr, len)) return -USER_EFAULT;
    const volatile uint8_t *src = (const volatile uint8_t *)(uintptr_t)addr;
    if (features.smap) __asm__ volatile ("stac" : : : "memory");
    for (uint64_t i = 0; i < len; ++i) {
        const uint8_t c = src[i];
        if (p->output_len < USER_OUTPUT_MAX - 1U) p->output[p->output_len++] = (char)c;
    }
    if (features.smap) __asm__ volatile ("clac" : : : "memory");
    p->output[p->output_len] = '\0';
    return (int64_t)len;
}

void user_syscall(struct user_regs *f)
{
    user_process_t *p = current;
    ++p->syscalls;
    switch (f->rax) {
    case SYS_EXIT:
        p->exit_code = f->rdi;
        p->regs = *f;
        end_process(p, USER_EXITED);
    case SYS_WRITE:
        f->rax = (uint64_t)sys_write(p, f->rdi, f->rsi);
        break;
    case SYS_YIELD:
        f->rax = 0;
        p->regs = *f;
        fx_save(p);
        if (g_ticks >= run_deadline) time_out_all();
        schedule_after(p);
    case SYS_GETPID:
        f->rax = p->pid;
        break;
    case SYS_UPTIME:
        f->rax = g_ticks * MS_PER_TICK;
        break;
    default:
        f->rax = (uint64_t)(int64_t)-USER_ENOSYS;
        break;
    }
    /* sysret to a non-canonical rip would fault in ring 0. */
    if (!canonical(f->rip)) {
        p->fault_vector = VECTOR_PAGE_FAULT;
        p->fault_rip = f->rip;
        end_process(p, USER_KILLED);
    }
}

/* --------------------------------------------------- faults and the timer */

void user_trap(struct user_trap_frame *t)
{
    user_process_t *p = current;
    struct user_regs *r = &p->regs;
    r->r15 = t->r15; r->r14 = t->r14; r->r13 = t->r13; r->r12 = t->r12;
    r->r11 = t->r11; r->r10 = t->r10; r->r9 = t->r9; r->r8 = t->r8;
    r->rbp = t->rbp; r->rdi = t->rdi; r->rsi = t->rsi; r->rdx = t->rdx;
    r->rcx = t->rcx; r->rbx = t->rbx; r->rax = t->rax;
    r->rip = t->rip; r->cs = t->cs; r->rflags = t->rflags; r->rsp = t->rsp; r->ss = t->ss;
    if (t->vector == VECTOR_TIMER) {
        isr_dispatch(VECTOR_TIMER, NULL);
        if (g_ticks >= run_deadline) time_out_all();
        if (g_ticks - slice_start >= USER_SLICE_TICKS) {
            ++p->preemptions;
            fx_save(p);
            schedule_after(p);
        }
        run_process(p);
    }
    p->fault_vector = (uint32_t)t->vector;
    p->fault_error = t->error;
    p->fault_rip = t->rip;
    if (t->vector == VECTOR_PAGE_FAULT) p->fault_address = read_cr(2);
    end_process(p, USER_KILLED);
}

const char *user_state_name(user_state_t s)
{
    switch (s) {
    case USER_FREE: return "free";
    case USER_READY: return "ready";
    case USER_EXITED: return "exited";
    case USER_KILLED: return "killed";
    case USER_TIMED_OUT: return "timed out";
    }
    return "unknown";
}

/* ------------------------------------------------------------ self test */

#define DECLARE_PROGRAM(name) extern const uint8_t user_prog_##name[], user_prog_##name##_end[]
DECLARE_PROGRAM(hello);
DECLARE_PROGRAM(spin);
DECLARE_PROGRAM(isolation);
DECLARE_PROGRAM(ymm_isolation);
DECLARE_PROGRAM(syscall_checks);
DECLARE_PROGRAM(kernel_write);
DECLARE_PROGRAM(kernel_read);
DECLARE_PROGRAM(null_read);
DECLARE_PROGRAM(code_write);
DECLARE_PROGRAM(privileged);
DECLARE_PROGRAM(port_io);
DECLARE_PROGRAM(breakpoint);
DECLARE_PROGRAM(stack_exec);
DECLARE_PROGRAM(stack_overflow);

#define VECTOR_UD 6U
#define VECTOR_GP 13U
#define PF_PRESENT 0x1ULL
#define PF_WRITE 0x2ULL
#define PF_USER 0x4ULL
#define PF_FETCH 0x10ULL
#define SELF_TEST_BUDGET_MS 5000U

struct user_case {
    const char *name;
    const uint8_t *start, *end;
    user_state_t state;
    uint32_t vector;          /* when killed */
    uint64_t error_bits;      /* page fault error bits that must be set */
    bool preempted;           /* must have been preempted at least once */
    bool in_guard;            /* the fault address must be in the stack guard page */
    const char *output;       /* exact output, or NULL */
};

static uint32_t text_len(const char *s)
{
    uint32_t n = 0;
    while (s[n]) ++n;
    return n;
}

static char *put_text(char *out, char *end, const char *s)
{
    while (*s && out < end) *out++ = *s++;
    return out;
}

static char *put_number(char *out, char *end, uint64_t v, unsigned base)
{
    char digits[20];
    unsigned n = 0;
    do { digits[n++] = "0123456789abcdef"[v % base]; v /= base; } while (v && n < sizeof digits);
    while (n && out < end) *out++ = digits[--n];
    return out;
}

int user_self_test(void (*print)(const char *line))
{
    static user_process_t procs[USER_PROCESS_MAX];
    const struct user_case cases[] = {
        {"hello", user_prog_hello, user_prog_hello_end, USER_EXITED, 0, 0, false, false, "hello from ring 3\n"},
        {"spin-a", user_prog_spin, user_prog_spin_end, USER_EXITED, 0, 0, true, false, NULL},
        {"spin-b", user_prog_spin, user_prog_spin_end, USER_EXITED, 0, 0, true, false, NULL},
        {"ymm-a", user_prog_ymm_isolation, user_prog_ymm_isolation_end, USER_EXITED, 0, 0, false, false, NULL},
        {"ymm-b", user_prog_ymm_isolation, user_prog_ymm_isolation_end, USER_EXITED, 0, 0, false, false, NULL},
        {"isolation-a", user_prog_isolation, user_prog_isolation_end, USER_EXITED, 0, 0, false, false, NULL},
        {"isolation-b", user_prog_isolation, user_prog_isolation_end, USER_EXITED, 0, 0, false, false, NULL},
        {"syscall-checks", user_prog_syscall_checks, user_prog_syscall_checks_end, USER_EXITED, 0, 0, false, false, NULL},
        {"kernel-write", user_prog_kernel_write, user_prog_kernel_write_end, USER_KILLED, VECTOR_PAGE_FAULT,
         PF_PRESENT | PF_WRITE | PF_USER, false, false, NULL},
        {"kernel-read", user_prog_kernel_read, user_prog_kernel_read_end, USER_KILLED, VECTOR_PAGE_FAULT,
         PF_PRESENT | PF_USER, false, false, NULL},
        {"null-read", user_prog_null_read, user_prog_null_read_end, USER_KILLED, VECTOR_PAGE_FAULT,
         PF_PRESENT | PF_USER, false, false, NULL},
        {"code-write", user_prog_code_write, user_prog_code_write_end, USER_KILLED, VECTOR_PAGE_FAULT,
         PF_PRESENT | PF_WRITE | PF_USER, false, false, NULL},
        {"privileged", user_prog_privileged, user_prog_privileged_end, USER_KILLED, VECTOR_GP, 0, false, false, NULL},
        {"port-io", user_prog_port_io, user_prog_port_io_end, USER_KILLED, VECTOR_GP, 0, false, false, NULL},
        {"breakpoint", user_prog_breakpoint, user_prog_breakpoint_end, USER_KILLED, VECTOR_GP, 0, false, false, NULL},
        {"stack-exec", user_prog_stack_exec, user_prog_stack_exec_end, USER_KILLED,
         features.nx ? VECTOR_PAGE_FAULT : VECTOR_UD, features.nx ? PF_PRESENT | PF_USER | PF_FETCH : 0, false, false, NULL},
        {"stack-overflow", user_prog_stack_overflow, user_prog_stack_overflow_end, USER_KILLED,
         VECTOR_PAGE_FAULT, PF_WRITE | PF_USER, false, true, NULL},
    };
    const uint32_t n = sizeof cases / sizeof cases[0];
    _Static_assert(sizeof cases / sizeof cases[0] <= USER_PROCESS_MAX, "one run holds every case");
    char line[160];
    char *const end = line + sizeof line - 1;
    if (!ready) { print("ring3: not initialised"); return -1; }
    for (uint32_t i = 0; i < n; ++i)
        if (user_spawn(&procs[i], cases[i].start, (uint32_t)(cases[i].end - cases[i].start), i + 1U) != 0) {
            print("ring3: out of memory for a process");
            for (uint32_t k = 0; k < i; ++k) free_process_pages(&procs[k]);
            return -1;
        }
    if (user_run(procs, n, SELF_TEST_BUDGET_MS) != 0) { print("ring3: run refused"); return -1; }
    int failures = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const user_process_t *p = &procs[i];
        const struct user_case *c = &cases[i];
        bool ok = p->state == c->state;
        if (c->state == USER_EXITED) ok = ok && p->exit_code == 0;
        if (c->state == USER_KILLED) ok = ok && p->fault_vector == c->vector &&
                                          (p->fault_error & c->error_bits) == c->error_bits;
        if (c->preempted) ok = ok && p->preemptions > 0;
        if (c->output) {
            const uint32_t want = text_len(c->output);
            ok = ok && p->output_len == want;
            for (uint32_t k = 0; ok && k < want; ++k) ok = p->output[k] == c->output[k];
        }
        if (c->in_guard) {
            const uint64_t guard = USER_STACK_TOP - USER_STACK_PAGES * PAGE_BYTES - PAGE_BYTES;
            ok = ok && p->fault_address >= guard && p->fault_address < guard + PAGE_BYTES;
        }
        if (!ok) ++failures;
        char *o = put_text(line, end, ok ? "RING3_CASE ok " : "RING3_CASE FAIL ");
        o = put_text(o, end, c->name);
        o = put_text(o, end, " pid=");
        o = put_number(o, end, p->pid, 10);
        o = put_text(o, end, " ");
        o = put_text(o, end, user_state_name(p->state));
        if (p->state == USER_EXITED) { o = put_text(o, end, " code="); o = put_number(o, end, p->exit_code, 10); }
        if (p->state == USER_KILLED) {
            o = put_text(o, end, " vector=");
            o = put_number(o, end, p->fault_vector, 10);
            o = put_text(o, end, " error=0x");
            o = put_number(o, end, p->fault_error, 16);
            if (p->fault_vector == VECTOR_PAGE_FAULT) {
                o = put_text(o, end, " address=0x");
                o = put_number(o, end, p->fault_address, 16);
            }
        }
        o = put_text(o, end, " preempted=");
        o = put_number(o, end, p->preemptions, 10);
        o = put_text(o, end, " syscalls=");
        o = put_number(o, end, p->syscalls, 10);
        *o = '\0';
        print(line);
    }
    char *o = put_text(line, end, "RING3_FEATURES nx=");
    o = put_number(o, end, features.nx, 10);
    o = put_text(o, end, " smep=");
    o = put_number(o, end, features.smep, 10);
    o = put_text(o, end, " smap=");
    o = put_number(o, end, features.smap, 10);
    o = put_text(o, end, " sse=");
    o = put_number(o, end, features.sse, 10);
    o = put_text(o, end, " xsave=");
    o = put_number(o, end, features.xsave, 10);
    *o = '\0';
    print(line);
    print(failures ? "RING3_TEST=FAIL" : "RING3_TEST=PASS");
    return failures ? -1 : 0;
}

/* --------------------------------------------------- Cooperative threads */

enum {
    KTHREAD_FREE = 0,
    KTHREAD_READY,
    KTHREAD_DONE
};

typedef struct {
    struct user_kernel_context ctx;
    kernel_thread_fn_t trampoline;
    uint64_t entry;
    uint64_t param;
    uint32_t tid;
    uint32_t exit_code;
    uint8_t  state;
} kernel_thread_slot_t;

static kernel_thread_slot_t kthreads[KERNEL_THREAD_MAX];
static struct user_kernel_context kthread_main_ctx;
static int kthread_active_slot = -1; /* -1 = main thread */
static uint32_t kthread_next_tid = 2U;

static void kernel_thread_entry_stub(void)
{
    const int slot = kthread_active_slot;
    uint32_t code = 0U;
    if (slot >= 0 && slot < (int)KERNEL_THREAD_MAX && kthreads[slot].trampoline) {
        code = kthreads[slot].trampoline(kthreads[slot].entry, kthreads[slot].param);
    }
    if (slot >= 0 && slot < (int)KERNEL_THREAD_MAX) {
        kthreads[slot].exit_code = code;
        kthreads[slot].state = KTHREAD_DONE;
    }
    kthread_active_slot = -1;
    user_context_resume(&kthread_main_ctx);
}

void kernel_thread_reset(void)
{
    for (uint32_t i = 0U; i < KERNEL_THREAD_MAX; ++i) {
        kthreads[i].state = KTHREAD_FREE;
        kthreads[i].tid = 0U;
        kthreads[i].exit_code = 0U;
        kthreads[i].trampoline = NULL;
    }
    kthread_active_slot = -1;
    kthread_next_tid = 2U;
}

int kernel_thread_spawn(kernel_thread_fn_t trampoline, uint64_t entry, uint64_t param,
                        void *stack_base, size_t stack_bytes, uint32_t *out_tid)
{
    if (!trampoline || !entry || !stack_base || stack_bytes < 4096U) return -USER_EINVAL;
    int slot = -1;
    for (uint32_t i = 0U; i < KERNEL_THREAD_MAX; ++i) {
        if (kthreads[i].state == KTHREAD_FREE) { slot = (int)i; break; }
    }
    if (slot < 0) return -1;

    uint64_t top = ((uint64_t)(uintptr_t)stack_base + (uint64_t)stack_bytes) & ~15ULL;
    /* SysV entry expects RSP % 16 == 8 (as if after CALL). */
    top -= 8ULL;

    kernel_thread_slot_t *t = &kthreads[slot];
    t->ctx.rbx = t->ctx.rbp = t->ctx.r12 = t->ctx.r13 = t->ctx.r14 = t->ctx.r15 = 0ULL;
    t->ctx.rsp = top;
    t->ctx.rip = (uint64_t)(uintptr_t)kernel_thread_entry_stub;
    t->trampoline = trampoline;
    t->entry = entry;
    t->param = param;
    t->tid = kthread_next_tid++;
    t->exit_code = 0U;
    t->state = KTHREAD_READY;
    if (out_tid) *out_tid = t->tid;
    return 0;
}

static int kthread_find_slot(uint32_t tid)
{
    for (uint32_t i = 0U; i < KERNEL_THREAD_MAX; ++i) {
        if (kthreads[i].state != KTHREAD_FREE && kthreads[i].tid == tid) return (int)i;
    }
    return -1;
}

static void kthread_step(int slot)
{
    if (slot < 0 || slot >= (int)KERNEL_THREAD_MAX || kthreads[slot].state != KTHREAD_READY)
        return;
    const int prev = kthread_active_slot;
    if (prev < 0) {
        if (user_context_save(&kthread_main_ctx) == 0) {
            kthread_active_slot = slot;
            user_context_resume(&kthreads[slot].ctx);
        }
    } else {
        if (user_context_save(&kthreads[prev].ctx) == 0) {
            kthread_active_slot = slot;
            user_context_resume(&kthreads[slot].ctx);
        }
    }
}

void kernel_thread_yield(void)
{
    if (kthread_active_slot >= 0) {
        /* Worker yields back to main thread (or next ready sibling). */
        const int cur = kthread_active_slot;
        int next = -1;
        for (uint32_t step = 1U; step < KERNEL_THREAD_MAX; ++step) {
            const uint32_t idx = ((uint32_t)cur + step) % KERNEL_THREAD_MAX;
            if (kthreads[idx].state == KTHREAD_READY) { next = (int)idx; break; }
        }
        if (user_context_save(&kthreads[cur].ctx) == 0) {
            if (next >= 0) {
                kthread_active_slot = next;
                user_context_resume(&kthreads[next].ctx);
            } else {
                kthread_active_slot = -1;
                user_context_resume(&kthread_main_ctx);
            }
        }
        return;
    }
    /* Main thread yields one turn to the first ready worker. */
    for (uint32_t i = 0U; i < KERNEL_THREAD_MAX; ++i) {
        if (kthreads[i].state == KTHREAD_READY) {
            kthread_step((int)i);
            break;
        }
    }
}

void kernel_thread_exit(uint32_t exit_code)
{
    const int slot = kthread_active_slot;
    if (slot >= 0 && slot < (int)KERNEL_THREAD_MAX) {
        kthreads[slot].exit_code = exit_code;
        kthreads[slot].state = KTHREAD_DONE;
        kthread_active_slot = -1;
        user_context_resume(&kthread_main_ctx);
    }
}

int kernel_thread_join(uint32_t tid, uint32_t timeout_ms, uint32_t *out_exit_code)
{
    const int slot = kthread_find_slot(tid);
    if (slot < 0) return -USER_EINVAL;
    const uint64_t deadline = (timeout_ms == 0xFFFFFFFFU)
                            ? ~0ULL
                            : g_ticks + ((uint64_t)timeout_ms + MS_PER_TICK - 1ULL) / MS_PER_TICK;
    while (kthreads[slot].state == KTHREAD_READY) {
        if (timeout_ms == 0U || g_ticks > deadline) return 1; /* timeout */
        kthread_step(slot);
    }
    if (out_exit_code) *out_exit_code = kthreads[slot].exit_code;
    return 0;
}

uint32_t kernel_thread_current_id(void)
{
    if (kthread_active_slot >= 0 && kthread_active_slot < (int)KERNEL_THREAD_MAX)
        return kthreads[kthread_active_slot].tid;
    return 1U;
}

int kernel_thread_get_exit_code(uint32_t tid, uint32_t *out_code)
{
    const int slot = kthread_find_slot(tid);
    if (slot < 0) return -USER_EINVAL;
    if (out_code) {
        *out_code = (kthreads[slot].state == KTHREAD_DONE) ? kthreads[slot].exit_code : 259U; /* STILL_ACTIVE */
    }
    return 0;
}
