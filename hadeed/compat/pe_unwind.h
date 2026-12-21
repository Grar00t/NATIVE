/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#ifndef NATIVE_PE_UNWIND_H
#define NATIVE_PE_UNWIND_H

/*
 * x64 table-based unwinding, as RtlLookupFunctionEntry and RtlVirtualUnwind do it: the
 * .pdata RUNTIME_FUNCTION table finds a function's UNWIND_INFO, whose codes undo its
 * prolog. An address in an epilog is unwound by emulating the epilog's instructions. A
 * function with no entry is a leaf: its return address is at RSP. Every stack read must
 * lie inside the caller's bounds, so a corrupt frame fails with ERR_BAD_UNWIND instead of
 * reading wild memory.
 */

#include "pe_loader.h"

#define PE_UNW_FLAG_NHANDLER  0x0U
#define PE_UNW_FLAG_EHANDLER  0x1U
#define PE_UNW_FLAG_UHANDLER  0x2U
#define PE_UNW_FLAG_CHAININFO 0x4U

#define PE_REG_RAX 0U
#define PE_REG_RCX 1U
#define PE_REG_RDX 2U
#define PE_REG_RBX 3U
#define PE_REG_RSP 4U
#define PE_REG_RBP 5U
#define PE_REG_RSI 6U
#define PE_REG_RDI 7U

/* gpr is indexed by x64 register number (RAX 0 .. R15 15); gpr[PE_REG_RSP] is RSP. */
typedef struct {
    uint64_t rip;
    uint64_t gpr[16];
    uint64_t xmm[16][2];
} pe_context_t;

/* Readable stack: [low, high). */
typedef struct {
    uint64_t low;
    uint64_t high;
} pe_stack_bounds_t;

typedef struct {
    uint32_t begin_rva;
    uint32_t end_rva;
    uint32_t unwind_rva;
} pe_runtime_function_t;

typedef struct {
    uint64_t              establisher_frame;
    const void           *handler;        /* language handler, or NULL */
    const void           *handler_data;   /* the data after its RVA in UNWIND_INFO */
    pe_runtime_function_t function;       /* the primary entry, when has_function */
    uint8_t               has_function;   /* 0: unwound as a leaf */
    uint8_t               in_prolog;
    uint8_t               in_epilog;
    uint8_t               machine_frame;
} pe_unwind_result_t;

/*
 * The primary RUNTIME_FUNCTION covering address in image: indirect entries are followed.
 * ERR_NO_FUNCTION_ENTRY when the address is outside the image or covered by no entry,
 * ERR_BAD_UNWIND when the table is malformed.
 */
int pe_lookup_function_entry(
    const pe_loaded_image_t *image,
    uint64_t                 address,
    pe_runtime_function_t   *out
);

/*
 * Unwinds ctx by one frame, in place: afterwards rip, RSP and the nonvolatile registers
 * are the caller's. image is the module holding ctx->rip, or NULL when none does, which
 * unwinds a leaf. handler_flags (PE_UNW_FLAG_EHANDLER and/or UHANDLER) asks for the
 * function's language handler of that kind; none is returned for an address in a prolog
 * or epilog.
 */
int pe_virtual_unwind(
    const pe_loaded_image_t *image,
    uint32_t                 handler_flags,
    pe_context_t            *ctx,
    const pe_stack_bounds_t *stack,
    pe_unwind_result_t      *out
);

#endif /* NATIVE_PE_UNWIND_H */
