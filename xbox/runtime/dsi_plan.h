// SPDX-License-Identifier: MIT
// The Wii's DSI handler's rules (mem_wii.c, dsi_wii.c), as pure functions the host tests run: which
// pages a faulting access needs, from its instruction; whether a retry would change anything; and
// how a PTE's R and C bits are cleared.
//
// DAR is the faulting instruction's EA, and for an access that crosses into a faulting second page a
// byte in its first word or double word, so in the first page (Broadway user's manual 1.0, 2.1.1
// p.55; PowerPC Programming Environments (PEM), Table 6-9 p.6-25); the access is restarted whole
// (BM 2.3.4.3 p.99). So the pages to map are DAR's and, when the access's bytes from DAR on run past
// it, the next one: the access's width comes from its instruction (wl_xb_dsi_width), up to 128 bytes
// for an lmw or stmw, never more than two pages. The old rule ("dsiold") took 8 bytes for every
// access.
//
// R and C are each in a byte of their own that the processor writes with unsynchronised byte stores,
// so a clear of one is a byte store that leaves the other's byte alone (BM 5.4.6 p.208; PEM 7.6.3
// p.7-64 and 7.6.3.2.2 p.7-65): R is bit 0x01 of the PTE's byte 6, C bit 0x80 of byte 7 (word 1 big
// endian: RPN, 3 bits, R, C, WIMG, a bit, PP).
#pragma once

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

// The rules' off switches (wl_xb_dsi_set_rules): the title folder's "dsiold" (WL_XB_DSIOLD) and
// "olddsifp" (WL_XB_OLDDSIFP).
enum {
    // the DSI handler as before: 8 bytes from DAR mapped whatever the access, a retry that changes
    // nothing retried, R and C cleared by a word read-modify-write, no check for a fault inside the
    // MMU lock, the segment registers and SDR1 set with translation on
    WL_XB_DSI_OLD = 1u << 0,
    // the slow path's trampoline keeps f0-f13 as doubles only (stfd/lfd): no paired-single second
    // halves, f14-f31 left to the callee's own saves
    WL_XB_DSI_OLD_FP = 1u << 1,
};
#if defined(__wii__)
void wl_xb_dsi_set_rules(uint32_t rules);
#else
static inline void wl_xb_dsi_set_rules(uint32_t rules) {
    (void)rules; // (no DSI on the host: its faults are the host's signal handler's)
}
#endif

#define WL_XB_DSI_OLD_BYTES 8u      // the old rule's width, and an instruction not known here
#define WL_XB_DSI_BLOCK 0x80000000u // a cache-block operation: DAR's 32-byte block (not a width)

// The bytes the access `insn` reads or writes (`xer` for lswx/stswx's count): D- and X-form integer
// loads and stores (1, 2, 4), lmw/stmw (4 a register from rt to r31), lswi/stswi (NB, 0 = 32),
// lswx/stswx (XER[25-31]), the floating-point forms (4, 8), lwarx/stwcx. and eciwx/ecowx (4), the
// paired singles' quantized loads and stores (8, or 4 with W = 1: the widest a GQR's type gives),
// WL_XB_DSI_BLOCK for dcbz, dcbz_l, dcbf, dcbst, dcbi, dcbt, dcbtst and icbi, and WL_XB_DSI_OLD_BYTES
// for anything else. Encodings: PEM Chapter 8; the paired singles' BM 2.2.3 and Chapter 12.
static inline uint32_t wl_xb_dsi_width(uint32_t insn, uint32_t xer) {
    uint32_t op = insn >> 26, rt = (insn >> 21) & 31u;
    if (op >= 32u && op <= 45u) {
        static const uint8_t sizes[14] = {4, 4, 1, 1, 4, 4, 1, 1, 2, 2, 2, 2, 2, 2};
        return sizes[op - 32u];
    }
    switch (op) {
    case 46: // lmw
    case 47: // stmw
        return 4u * (32u - rt);
    case 48: case 49: case 52: case 53: // lfs lfsu stfs stfsu
        return 4u;
    case 50: case 51: case 54: case 55: // lfd lfdu stfd stfdu
        return 8u;
    case 56: case 57: case 60: case 61: // psq_l psq_lu psq_st psq_stu: W is bit 16
        return (insn & (1u << 15)) != 0 ? 4u : 8u;
    case 4:
        if (((insn >> 1) & 0x3FFu) == 1014u) {
            return WL_XB_DSI_BLOCK; // dcbz_l
        }
        switch ((insn >> 1) & 0x3Fu) {
        case 6: case 7: case 38: case 39: // psq_lx psq_stx psq_lux psq_stux: W is bit 21
            return (insn & (1u << 10)) != 0 ? 4u : 8u;
        default:
            return WL_XB_DSI_OLD_BYTES;
        }
    case 31:
        switch ((insn >> 1) & 0x3FFu) {
        case 87: case 119: case 215: case 247: // lbzx lbzux stbx stbux
            return 1u;
        case 279: case 311: case 343: case 375: case 407: case 439: case 790: case 918: // lhzx .. sthbrx
            return 2u;
        case 23: case 55: case 151: case 183: case 534: case 662: // lwzx lwzux stwx stwux lwbrx stwbrx
        case 20: case 150: case 310: case 438: // lwarx stwcx. eciwx ecowx
        case 535: case 567: case 663: case 695: case 983: // lfsx lfsux stfsx stfsux stfiwx
            return 4u;
        case 599: case 631: case 727: case 759: // lfdx lfdux stfdx stfdux
            return 8u;
        case 597: case 725: { // lswi stswi: NB in the rb field, 0 meaning 32
            uint32_t nb = (insn >> 11) & 31u;
            return nb != 0 ? nb : 32u;
        }
        case 533: case 661: // lswx stswx: XER[25-31]
            return xer & 0x7Fu;
        case 1014: case 86: case 54: case 470: case 278: case 246: case 982: // dcbz dcbf dcbst dcbi dcbt dcbtst icbi
            return WL_XB_DSI_BLOCK;
        default:
            return WL_XB_DSI_OLD_BYTES;
        }
    default:
        return WL_XB_DSI_OLD_BYTES;
    }
}

// The last byte the access at `dar` may reach (`old`: the old rule's 8 bytes). A string access of
// no bytes reaches DAR's alone.
static inline uint32_t wl_xb_dsi_last(uint32_t dar, uint32_t insn, uint32_t xer, bool old) {
    uint32_t width = old ? WL_XB_DSI_OLD_BYTES : wl_xb_dsi_width(insn, xer);
    if (width == WL_XB_DSI_BLOCK) {
        return dar | 31u;
    }
    return dar + (width != 0 ? width - 1u : 0u);
}

// The pages a DSI at `dar` maps (page-aligned EAs into page[]; 1 or 2 of them): DAR's, and the
// next when `last` is in it and below `span` (the guest's EAs).
static inline uint32_t wl_xb_dsi_pages(uint32_t dar, uint32_t last, uint32_t span, uint32_t page[2]) {
    page[0] = dar & ~0xFFFu;
    if ((last >> 12) != (dar >> 12) && last < span && last > dar) {
        page[1] = last & ~0xFFFu;
        return 2u;
    }
    return 1u;
}

// What the fast path does with its pages' results (`a` DAR's page, `b` the next one's when `cross`):
// 0 the page needs the slow path (not guest RAM, or it needs I/O), 1 mapped now, 2 mapped already.
enum {
    WL_XB_DSI_SLOW = 0u,  // the slow path's (a device, I/O, or a report)
    WL_XB_DSI_RETRY = 1u, // a page was mapped: the access runs again
    WL_XB_DSI_IDLE = 3u,  // every page the access needs was mapped already: a retry would fault again
                          // (the slow path looks once more and reports it)
    WL_XB_DSI_LOCKED = 4u, // (mem_wii.c) a fault on guest RAM inside the MMU lock: the slow path reports it
};
static inline uint32_t wl_xb_dsi_verdict(bool cross, uint32_t a, uint32_t b, bool old) {
    if (cross) {
        if (a != 0 && b == 1u) {
            return WL_XB_DSI_RETRY;
        }
        if (a == 2u && b == 2u && !old) {
            return WL_XB_DSI_IDLE;
        }
        if (a == 2u && b == 0) {
            return WL_XB_DSI_SLOW; // the second page is a device, a hole, or needs I/O
        }
        return a == 1u ? WL_XB_DSI_RETRY : WL_XB_DSI_SLOW;
    }
    if (a == 2u && !old) {
        return WL_XB_DSI_IDLE;
    }
    return a == 1u ? WL_XB_DSI_RETRY : WL_XB_DSI_SLOW;
}

// A PTE's R and C (word 1's 0x100 and 0x080) cleared in the table by byte stores, `pte` its first
// byte (word 0's): each bit's own byte read, the bit cleared, the byte written, the other bytes left
// as the processor may be writing them.
#define WL_XB_PTE_R_BYTE 6u
#define WL_XB_PTE_R_BIT 0x01u
#define WL_XB_PTE_C_BYTE 7u
#define WL_XB_PTE_C_BIT 0x80u
static inline void wl_xb_pte_clear_rc(volatile uint8_t *pte, bool r, bool c) {
    if (r) {
        pte[WL_XB_PTE_R_BYTE] = (uint8_t)(pte[WL_XB_PTE_R_BYTE] & ~WL_XB_PTE_R_BIT);
    }
    if (c) {
        pte[WL_XB_PTE_C_BYTE] = (uint8_t)(pte[WL_XB_PTE_C_BYTE] & ~WL_XB_PTE_C_BIT);
    }
}

#ifdef __cplusplus
}
#endif
