/* Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../LICENSE. */
#include "pe_unwind.h"

#ifndef PE_FREESTANDING
#include <string.h>
#endif

#define RF_SIZE            12U
#define UNWIND_HEADER      4U
#define CHAIN_DEPTH_MAX    32U

#define UWOP_PUSH_NONVOL     0U
#define UWOP_ALLOC_LARGE     1U
#define UWOP_ALLOC_SMALL     2U
#define UWOP_SET_FPREG       3U
#define UWOP_SAVE_NONVOL     4U
#define UWOP_SAVE_NONVOL_FAR 5U
#define UWOP_EPILOG          6U   /* version 2 only: epilog location, no effect here */
#define UWOP_SPARE_CODE      7U
#define UWOP_SAVE_XMM128     8U
#define UWOP_SAVE_XMM128_FAR 9U
#define UWOP_PUSH_MACHFRAME  10U

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8U));
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U) | ((uint32_t)p[3] << 24U);
}

static int read_stack(const pe_stack_bounds_t *stack, uint64_t addr, uint64_t *out) {
    if (addr < stack->low || addr > stack->high || stack->high - addr < 8U) {
        return ERR_BAD_UNWIND;
    }
    const uint8_t *p = (const uint8_t *)(uintptr_t)addr;
    *out = (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4U) << 32U);
    return ERR_OK;
}

static int read_stack_xmm(const pe_stack_bounds_t *stack, uint64_t addr, uint64_t out[2]) {
    if (addr > UINT64_MAX - 8U) {
        return ERR_BAD_UNWIND;
    }
    int rc = read_stack(stack, addr, &out[0]);
    return rc != ERR_OK ? rc : read_stack(stack, addr + 8U, &out[1]);
}

static int read_rf(const pe_loaded_image_t *img, size_t at, pe_runtime_function_t *out) {
    if (at > img->image_size || img->image_size - at < RF_SIZE) {
        return ERR_BAD_UNWIND;
    }
    const uint8_t *p = img->image_base + at;
    out->begin_rva = rd32(p);
    out->end_rva = rd32(p + 4U);
    out->unwind_rva = rd32(p + 8U);
    if (out->begin_rva >= out->end_rva || out->end_rva > img->image_size) {
        return ERR_BAD_UNWIND;
    }
    return ERR_OK;
}

int pe_lookup_function_entry(const pe_loaded_image_t *image, uint64_t address, pe_runtime_function_t *out) {
    if (image == NULL || image->image_base == NULL || out == NULL) {
        return ERR_INVALID_ARG;
    }
    const uint64_t base = (uint64_t)(uintptr_t)image->image_base;
    if (address < base || address - base >= image->image_size) {
        return ERR_NO_FUNCTION_ENTRY;
    }
    const uint32_t rva = (uint32_t)(address - base);
    const image_data_directory_t dir = pe_data_directory(image, IMAGE_DIRECTORY_ENTRY_EXCEPTION);
    if (dir.virtual_address == 0U || dir.size < RF_SIZE) {
        return ERR_NO_FUNCTION_ENTRY;
    }
    if (dir.virtual_address < image->opt.size_of_headers ||
        (uint64_t)dir.virtual_address + dir.size > (uint64_t)image->image_size) {
        return ERR_BAD_UNWIND;
    }
    uint32_t lo = 0U;
    uint32_t hi = dir.size / RF_SIZE;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2U;
        pe_runtime_function_t rf;
        int rc = read_rf(image, (size_t)dir.virtual_address + (size_t)mid * RF_SIZE, &rf);
        if (rc != ERR_OK) {
            return rc;
        }
        if (rva < rf.begin_rva) {
            hi = mid;
        } else if (rva >= rf.end_rva) {
            lo = mid + 1U;
        } else {
            /* Bit 0 marks an indirect entry: the RVA of the real RUNTIME_FUNCTION. */
            for (uint32_t hops = 0U; (rf.unwind_rva & 1U) != 0U; ++hops) {
                if (hops == CHAIN_DEPTH_MAX) {
                    return ERR_BAD_UNWIND;
                }
                rc = read_rf(image, (size_t)(rf.unwind_rva & ~1U), &rf);
                if (rc != ERR_OK) {
                    return rc;
                }
            }
            if (rf.unwind_rva < image->opt.size_of_headers ||
                (uint64_t)rf.unwind_rva + UNWIND_HEADER > (uint64_t)image->image_size) {
                return ERR_BAD_UNWIND;
            }
            *out = rf;
            return ERR_OK;
        }
    }
    return ERR_NO_FUNCTION_ENTRY;
}

/* ------------------------------------------------------------- epilogs */

typedef struct {
    const pe_loaded_image_t *img;
    uint64_t                 pc;
} code_reader_t;

/* The code byte at pc + i, or -1 outside the image. */
static int code_at(const code_reader_t *r, uint64_t i) {
    const uint64_t base = (uint64_t)(uintptr_t)r->img->image_base;
    const uint64_t at = r->pc + i;
    if (at < r->pc || at < base || at - base >= r->img->image_size) {
        return -1;
    }
    return r->img->image_base[at - base];
}

static int32_t code_s32(const code_reader_t *r, uint64_t i) {
    uint32_t v = 0U;
    for (unsigned k = 0U; k < 4U; ++k) {
        v |= (uint32_t)(uint8_t)code_at(r, i + k) << (8U * k);
    }
    return (int32_t)v;
}

/*
 * Decides whether rip is in an epilog: an optional "add rsp, imm" or "lea rsp, [frame
 * register + disp]", any number of "pop reg", then ret, or a jmp leaving the function
 * (a tail call). With emulate set, carries the epilog out on ctx.
 */
static int epilog_at(const pe_loaded_image_t *img, const pe_runtime_function_t *fn, uint8_t frame_reg,
                     pe_context_t *ctx, const pe_stack_bounds_t *stack, int emulate, int *out_rc) {
    code_reader_t r = { img, ctx->rip };
    const uint64_t base = (uint64_t)(uintptr_t)img->image_base;
    uint64_t i = 0U;
    uint64_t rsp = ctx->gpr[PE_REG_RSP];
    *out_rc = ERR_OK;

    const int b0 = code_at(&r, 0U);
    const int b1 = code_at(&r, 1U);
    const int b2 = code_at(&r, 2U);
    if (b0 == 0x48 && b1 == 0x83 && b2 == 0xC4) {
        rsp += (uint64_t)(int64_t)(int8_t)code_at(&r, 3U);
        i = 4U;
    } else if (b0 == 0x48 && b1 == 0x81 && b2 == 0xC4) {
        rsp += (uint64_t)(int64_t)code_s32(&r, 3U);
        i = 7U;
    } else if ((b0 == 0x48 || b0 == 0x49) && b1 == 0x8D && b2 >= 0 && ((b2 >> 3) & 7) == 4) {
        const unsigned mod = (unsigned)b2 >> 6U;
        const unsigned rm = ((unsigned)b2 & 7U) | (b0 == 0x49 ? 8U : 0U);
        if (frame_reg == 0U || rm != frame_reg || (rm & 7U) == 4U || (mod != 1U && mod != 2U)) {
            return 0;
        }
        if (mod == 1U) {
            rsp = ctx->gpr[rm] + (uint64_t)(int64_t)(int8_t)code_at(&r, 3U);
            i = 4U;
        } else {
            rsp = ctx->gpr[rm] + (uint64_t)(int64_t)code_s32(&r, 3U);
            i = 7U;
        }
    }

    /* The pops: checked first, emulated only once the terminator is known. */
    const uint64_t pops_start = i;
    for (;;) {
        const int c = code_at(&r, i);
        if (c >= 0x58 && c <= 0x5F) {
            ++i;
        } else if (c == 0x41) {
            const int d = code_at(&r, i + 1U);
            if (d < 0x58 || d > 0x5F) {
                break;
            }
            i += 2U;
        } else {
            break;
        }
    }
    const int t0 = code_at(&r, i);
    const int t1 = code_at(&r, i + 1U);
    int ok = 0;
    if (t0 == 0xC3 || t0 == 0xC2 || (t0 == 0xF3 && t1 == 0xC3)) {
        ok = 1;
    } else if (t0 == 0xE9 || t0 == 0xEB) {
        const uint64_t len = t0 == 0xE9 ? 5U : 2U;
        const int64_t rel = t0 == 0xE9 ? (int64_t)code_s32(&r, i + 1U) : (int64_t)(int8_t)t1;
        const uint64_t target = ctx->rip + i + len + (uint64_t)rel;
        ok = target < base + fn->begin_rva || target >= base + fn->end_rva;
    } else if (t0 == 0xFF && t1 == 0x25) {
        ok = 1;
    } else if (t0 == 0x48 && t1 == 0xFF && code_at(&r, i + 2U) == 0x25) {
        ok = 1;
    }
    if (!ok || !emulate) {
        return ok;
    }

    for (uint64_t k = pops_start; k < i;) {
        unsigned reg = 0U;
        const int c = code_at(&r, k);
        if (c == 0x41) {
            reg = 8U + ((unsigned)code_at(&r, k + 1U) & 7U);
            k += 2U;
        } else {
            reg = (unsigned)c & 7U;
            k += 1U;
        }
        uint64_t v = 0U;
        if ((*out_rc = read_stack(stack, rsp, &v)) != ERR_OK) {
            return 1;
        }
        ctx->gpr[reg] = v;
        rsp += 8U;
    }
    uint64_t ret = 0U;
    if ((*out_rc = read_stack(stack, rsp, &ret)) != ERR_OK) {
        return 1;
    }
    ctx->rip = ret;
    ctx->gpr[PE_REG_RSP] = rsp + 8U;
    return 1;
}

/* ---------------------------------------------------------- unwind codes */

typedef struct {
    const uint8_t *info;
    uint8_t        version;
    uint8_t        flags;
    uint8_t        prolog_size;
    uint8_t        code_count;
    uint8_t        frame_reg;
    uint8_t        frame_offset;
    const uint8_t *codes;
    const uint8_t *tail;   /* after the codes, padded to an even count */
} unwind_info_t;

static int read_unwind_info(const pe_loaded_image_t *img, uint32_t rva, unwind_info_t *out) {
    if ((uint64_t)rva + UNWIND_HEADER > (uint64_t)img->image_size) {
        return ERR_BAD_UNWIND;
    }
    const uint8_t *p = img->image_base + rva;
    out->info = p;
    out->version = p[0] & 7U;
    out->flags = p[0] >> 3U;
    out->prolog_size = p[1];
    out->code_count = p[2];
    out->frame_reg = p[3] & 0xFU;
    out->frame_offset = p[3] >> 4U;
    if (out->version != 1U && out->version != 2U) {
        return ERR_BAD_UNWIND;
    }
    const uint64_t codes_bytes = (uint64_t)((out->code_count + 1U) & ~1U) * 2U;
    const uint64_t tail_need = (out->flags & PE_UNW_FLAG_CHAININFO) != 0U ? RF_SIZE
                             : (out->flags & (PE_UNW_FLAG_EHANDLER | PE_UNW_FLAG_UHANDLER)) != 0U ? 4U : 0U;
    if ((uint64_t)rva + UNWIND_HEADER + codes_bytes + tail_need > (uint64_t)img->image_size) {
        return ERR_BAD_UNWIND;
    }
    out->codes = p + UNWIND_HEADER;
    out->tail = out->codes + codes_bytes;
    return ERR_OK;
}

static unsigned code_slots(unsigned op, unsigned info) {
    switch (op) {
    case UWOP_ALLOC_LARGE:     return info == 0U ? 2U : 3U;
    case UWOP_SAVE_NONVOL:     return 2U;
    case UWOP_SAVE_NONVOL_FAR: return 3U;
    case UWOP_EPILOG:          return 2U;
    case UWOP_SAVE_XMM128:     return 2U;
    case UWOP_SAVE_XMM128_FAR: return 3U;
    default:                   return 1U;
    }
}

/* Whether the code at slot index has run at prolog offset pc_offset. */
static int code_ran(const unwind_info_t *u, unsigned index, uint64_t pc_offset, int whole) {
    return whole || pc_offset >= u->prolog_size || (uint64_t)u->codes[index * 2U] <= pc_offset;
}

/* Undoes the codes of u that have run. frame is the establisher frame. */
static int apply_codes(const unwind_info_t *u, uint64_t pc_offset, int whole, uint64_t frame,
                       pe_context_t *ctx, const pe_stack_bounds_t *stack, int *mach_frame) {
    for (unsigned i = 0U; i < u->code_count;) {
        const unsigned op = u->codes[i * 2U + 1U] & 0xFU;
        const unsigned info = u->codes[i * 2U + 1U] >> 4U;
        const unsigned slots = code_slots(op, info);
        if (i + slots > u->code_count) {
            return ERR_BAD_UNWIND;
        }
        if ((op == UWOP_EPILOG || op == UWOP_SPARE_CODE) && u->version == 1U) {
            return ERR_BAD_UNWIND;   /* the obsolete SAVE_XMM forms */
        }
        if (op > UWOP_PUSH_MACHFRAME) {
            return ERR_BAD_UNWIND;
        }
        if (op == UWOP_EPILOG || op == UWOP_SPARE_CODE || !code_ran(u, i, pc_offset, whole)) {
            i += slots;
            continue;
        }
        const uint8_t *next = u->codes + (size_t)(i + 1U) * 2U;
        uint64_t v = 0U;
        int rc = ERR_OK;
        switch (op) {
        case UWOP_PUSH_NONVOL:
            rc = read_stack(stack, ctx->gpr[PE_REG_RSP], &v);
            ctx->gpr[info] = v;
            ctx->gpr[PE_REG_RSP] += 8U;
            break;
        case UWOP_ALLOC_LARGE:
            ctx->gpr[PE_REG_RSP] += info == 0U ? (uint64_t)rd16(next) * 8U : (uint64_t)rd32(next);
            break;
        case UWOP_ALLOC_SMALL:
            ctx->gpr[PE_REG_RSP] += (uint64_t)info * 8U + 8U;
            break;
        case UWOP_SET_FPREG:
            if (u->frame_reg == 0U) {
                return ERR_BAD_UNWIND;
            }
            ctx->gpr[PE_REG_RSP] = ctx->gpr[u->frame_reg] - (uint64_t)u->frame_offset * 16U;
            break;
        case UWOP_SAVE_NONVOL:
            rc = read_stack(stack, frame + (uint64_t)rd16(next) * 8U, &v);
            ctx->gpr[info] = v;
            break;
        case UWOP_SAVE_NONVOL_FAR:
            rc = read_stack(stack, frame + (uint64_t)rd32(next), &v);
            ctx->gpr[info] = v;
            break;
        case UWOP_SAVE_XMM128:
            rc = read_stack_xmm(stack, frame + (uint64_t)rd16(next) * 16U, ctx->xmm[info]);
            break;
        case UWOP_SAVE_XMM128_FAR:
            rc = read_stack_xmm(stack, frame + (uint64_t)rd32(next), ctx->xmm[info]);
            break;
        case UWOP_PUSH_MACHFRAME: {
            const uint64_t at = ctx->gpr[PE_REG_RSP] + (info != 0U ? 8U : 0U);
            uint64_t rip = 0U;
            uint64_t rsp = 0U;
            rc = read_stack(stack, at, &rip);
            if (rc == ERR_OK) {
                rc = read_stack(stack, at + 24U, &rsp);
            }
            ctx->rip = rip;
            ctx->gpr[PE_REG_RSP] = rsp;
            *mach_frame = 1;
            break;
        }
        default:
            break;
        }
        if (rc != ERR_OK) {
            return rc;
        }
        i += slots;
    }
    return ERR_OK;
}

static int set_fpreg_ran(const unwind_info_t *u, uint64_t pc_offset) {
    for (unsigned i = 0U; i < u->code_count;) {
        const unsigned op = u->codes[i * 2U + 1U] & 0xFU;
        const unsigned info = u->codes[i * 2U + 1U] >> 4U;
        if (op == UWOP_SET_FPREG) {
            return code_ran(u, i, pc_offset, 0);
        }
        i += code_slots(op, info);
    }
    return 0;
}

int pe_virtual_unwind(const pe_loaded_image_t *image, uint32_t handler_flags, pe_context_t *ctx,
                      const pe_stack_bounds_t *stack, pe_unwind_result_t *out) {
    if (ctx == NULL || stack == NULL || out == NULL) {
        return ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    pe_runtime_function_t fn;
    int rc = image != NULL ? pe_lookup_function_entry(image, ctx->rip, &fn) : ERR_NO_FUNCTION_ENTRY;
    if (rc == ERR_NO_FUNCTION_ENTRY) {
        /* A leaf: no frame, the return address is at RSP. */
        uint64_t ret = 0U;
        if ((rc = read_stack(stack, ctx->gpr[PE_REG_RSP], &ret)) != ERR_OK) {
            return rc;
        }
        out->establisher_frame = ctx->gpr[PE_REG_RSP];
        ctx->rip = ret;
        ctx->gpr[PE_REG_RSP] += 8U;
        return ERR_OK;
    }
    if (rc != ERR_OK) {
        return rc;
    }
    out->has_function = 1U;
    out->function = fn;

    unwind_info_t u;
    if ((rc = read_unwind_info(image, fn.unwind_rva, &u)) != ERR_OK) {
        return rc;
    }
    const uint64_t base = (uint64_t)(uintptr_t)image->image_base;
    const uint64_t pc_offset = ctx->rip - (base + fn.begin_rva);

    uint64_t frame = ctx->gpr[PE_REG_RSP];
    if (u.frame_reg != 0U && set_fpreg_ran(&u, pc_offset)) {
        frame = ctx->gpr[u.frame_reg] - (uint64_t)u.frame_offset * 16U;
    }
    out->establisher_frame = frame;

    if (pc_offset >= u.prolog_size) {
        int erc = ERR_OK;
        if (epilog_at(image, &fn, u.frame_reg, ctx, stack, 1, &erc)) {
            out->in_epilog = 1U;
            return erc;
        }
    } else {
        out->in_prolog = 1U;
    }

    int mach_frame = 0;
    if ((rc = apply_codes(&u, pc_offset, 0, frame, ctx, stack, &mach_frame)) != ERR_OK) {
        return rc;
    }
    for (unsigned depth = 0U; (u.flags & PE_UNW_FLAG_CHAININFO) != 0U; ++depth) {
        pe_runtime_function_t chained;
        if (depth == CHAIN_DEPTH_MAX ||
            (rc = read_rf(image, (size_t)(u.tail - image->image_base), &chained)) != ERR_OK ||
            (rc = read_unwind_info(image, chained.unwind_rva, &u)) != ERR_OK) {
            return rc != ERR_OK ? rc : ERR_BAD_UNWIND;
        }
        /* A chained parent's prolog has run in full. */
        if ((rc = apply_codes(&u, 0U, 1, frame, ctx, stack, &mach_frame)) != ERR_OK) {
            return rc;
        }
    }
    if (!mach_frame) {
        uint64_t ret = 0U;
        if ((rc = read_stack(stack, ctx->gpr[PE_REG_RSP], &ret)) != ERR_OK) {
            return rc;
        }
        ctx->rip = ret;
        ctx->gpr[PE_REG_RSP] += 8U;
    }
    out->machine_frame = (uint8_t)mach_frame;

    /* The handler of the last UNWIND_INFO in the chain belongs to the function. */
    const uint32_t kinds = u.flags & (PE_UNW_FLAG_EHANDLER | PE_UNW_FLAG_UHANDLER);
    if ((kinds & handler_flags) != 0U && !out->in_prolog) {
        const uint32_t handler_rva = rd32(u.tail);
        if (handler_rva < image->opt.size_of_headers || handler_rva >= image->image_size) {
            return ERR_BAD_UNWIND;
        }
        out->handler = image->image_base + handler_rva;
        out->handler_data = u.tail + 4U;
    }
    return ERR_OK;
}
