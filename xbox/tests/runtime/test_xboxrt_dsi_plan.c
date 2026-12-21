// SPDX-License-Identifier: MIT
// The Wii's DSI handler's rules (xbox/runtime/dsi_plan.h), portable: an access's width from its
// instruction (lmw/stmw, the string forms, FP and paired-single loads and stores, the cache-block
// operations), the pages a fault at DAR maps (lmw across a page, lfd at 0xFFC, dcbz, a halfword at
// 0xFFF), the verdict that turns a retry that would change nothing into a report, and R and C
// cleared by byte stores that keep a C the processor sets between the load and the store.
#include <string.h>

#include "greatest.h"
#include "xbox/runtime/dsi_plan.h"

#define SPAN 0x20000000u

static uint32_t d_form(uint32_t op, uint32_t rt, uint32_t ra, uint32_t d) {
    return (op << 26) | (rt << 21) | (ra << 16) | (d & 0xFFFFu);
}

static uint32_t x_form(uint32_t rt, uint32_t ra, uint32_t rb, uint32_t xo) {
    return (31u << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (xo << 1);
}

// psq_l/psq_st (D-form, W bit 16) and psq_lx/psq_stx (op 4, W bit 21)
static uint32_t psq(uint32_t op, uint32_t w) {
    return (op << 26) | (1u << 21) | (3u << 16) | (w << 15) | (0u << 12) | 8u;
}

static uint32_t psqx(uint32_t xo, uint32_t w) {
    return (4u << 26) | (1u << 21) | (3u << 16) | (4u << 11) | (w << 10) | (xo << 1);
}

TEST widths(void) {
    ASSERT_EQ(4u, wl_xb_dsi_width(d_form(32, 3, 4, 0), 0));        // lwz
    ASSERT_EQ(1u, wl_xb_dsi_width(d_form(38, 3, 4, 0), 0));        // stb
    ASSERT_EQ(2u, wl_xb_dsi_width(d_form(40, 3, 4, 0), 0));        // lhz
    ASSERT_EQ(2u, wl_xb_dsi_width(d_form(45, 3, 4, 0), 0));        // sthu
    ASSERT_EQ(4u * 12u, wl_xb_dsi_width(d_form(46, 20, 4, 0), 0)); // lmw r20: r20..r31
    ASSERT_EQ(4u, wl_xb_dsi_width(d_form(47, 31, 4, 0), 0));       // stmw r31
    ASSERT_EQ(128u, wl_xb_dsi_width(d_form(47, 0, 4, 0), 0));      // stmw r0: all 32
    ASSERT_EQ(4u, wl_xb_dsi_width(d_form(48, 1, 4, 0), 0));        // lfs
    ASSERT_EQ(8u, wl_xb_dsi_width(d_form(50, 1, 4, 0), 0));        // lfd
    ASSERT_EQ(8u, wl_xb_dsi_width(d_form(55, 1, 4, 0), 0));        // stfdu
    ASSERT_EQ(8u, wl_xb_dsi_width(psq(56, 0), 0));                 // psq_l, a pair
    ASSERT_EQ(4u, wl_xb_dsi_width(psq(60, 1), 0));                 // psq_st, one
    ASSERT_EQ(8u, wl_xb_dsi_width(psqx(6, 0), 0));                 // psq_lx
    ASSERT_EQ(4u, wl_xb_dsi_width(psqx(39, 1), 0));                // psq_stux, one
    ASSERT_EQ(WL_XB_DSI_BLOCK, wl_xb_dsi_width((4u << 26) | (3u << 16) | (4u << 11) | (1014u << 1), 0)); // dcbz_l
    ASSERT_EQ(4u, wl_xb_dsi_width(x_form(3, 4, 5, 534), 0));       // lwbrx
    ASSERT_EQ(2u, wl_xb_dsi_width(x_form(3, 4, 5, 918), 0));       // sthbrx
    ASSERT_EQ(1u, wl_xb_dsi_width(x_form(3, 4, 5, 247), 0));       // stbux
    ASSERT_EQ(8u, wl_xb_dsi_width(x_form(1, 4, 5, 631), 0));       // lfdux
    ASSERT_EQ(4u, wl_xb_dsi_width(x_form(1, 4, 5, 983), 0));       // stfiwx
    ASSERT_EQ(4u, wl_xb_dsi_width(x_form(3, 4, 5, 150) | 1u, 0));  // stwcx.
    ASSERT_EQ(32u, wl_xb_dsi_width(x_form(3, 4, 0, 725), 0));      // stswi NB 0: 32
    ASSERT_EQ(7u, wl_xb_dsi_width(x_form(3, 4, 7, 597), 0));       // lswi NB 7
    ASSERT_EQ(5u, wl_xb_dsi_width(x_form(3, 4, 5, 533), 0x20000005u)); // lswx: XER's count
    ASSERT_EQ(WL_XB_DSI_BLOCK, wl_xb_dsi_width(x_form(0, 4, 5, 1014), 0)); // dcbz
    ASSERT_EQ(WL_XB_DSI_BLOCK, wl_xb_dsi_width(x_form(0, 4, 5, 86), 0));   // dcbf
    ASSERT_EQ(WL_XB_DSI_OLD_BYTES, wl_xb_dsi_width(x_form(3, 4, 5, 266), 0)); // add: not an access
    ASSERT_EQ(WL_XB_DSI_OLD_BYTES, wl_xb_dsi_width(0, 0));                    // no instruction
    PASS();
}

TEST pages_across(void) {
    uint32_t page[2];
    // lmw r20 at 0x1FF0: 48 bytes, into the next page (the old 8 bytes stopped at 0x1FF7)
    uint32_t lmw = d_form(46, 20, 4, 0);
    uint32_t last = wl_xb_dsi_last(0x1FF0u, lmw, 0, false);
    ASSERT_EQ(0x201Fu, last);
    ASSERT_EQ(2u, wl_xb_dsi_pages(0x1FF0u, last, SPAN, page));
    ASSERT_EQ(0x1000u, page[0]);
    ASSERT_EQ(0x2000u, page[1]);
    ASSERT_EQ(1u, wl_xb_dsi_pages(0x1FF0u, wl_xb_dsi_last(0x1FF0u, lmw, 0, true), SPAN, page));
    // ...and at 0x1FC0 it stays in its page
    ASSERT_EQ(1u, wl_xb_dsi_pages(0x1FC0u, wl_xb_dsi_last(0x1FC0u, lmw, 0, false), SPAN, page));
    // lfd at 0xFFC: 8 bytes across
    ASSERT_EQ(2u, wl_xb_dsi_pages(0xFFCu, wl_xb_dsi_last(0xFFCu, d_form(50, 1, 4, 0), 0, false), SPAN, page));
    ASSERT_EQ(0x1000u, page[1]);
    // a halfword at 0xFFF crosses; a byte there does not (the old rule mapped the next page for it)
    ASSERT_EQ(2u, wl_xb_dsi_pages(0xFFFu, wl_xb_dsi_last(0xFFFu, d_form(40, 3, 4, 0), 0, false), SPAN, page));
    ASSERT_EQ(1u, wl_xb_dsi_pages(0xFFFu, wl_xb_dsi_last(0xFFFu, d_form(34, 3, 4, 0), 0, false), SPAN, page));
    ASSERT_EQ(2u, wl_xb_dsi_pages(0xFFFu, wl_xb_dsi_last(0xFFFu, d_form(34, 3, 4, 0), 0, true), SPAN, page));
    // dcbz: DAR's 32-byte block, never across
    ASSERT_EQ(0xFFFu, wl_xb_dsi_last(0xFE4u, x_form(0, 4, 5, 1014), 0, false));
    ASSERT_EQ(1u, wl_xb_dsi_pages(0xFE4u, 0xFFFu, SPAN, page));
    // lswx of no bytes: DAR's page alone
    ASSERT_EQ(0x1FFCu, wl_xb_dsi_last(0x1FFCu, x_form(3, 4, 5, 533), 0, false));
    // the last page of the span: nothing past it
    ASSERT_EQ(1u, wl_xb_dsi_pages(SPAN - 4u, wl_xb_dsi_last(SPAN - 4u, d_form(50, 1, 4, 0), 0, false), SPAN, page));
    ASSERT_EQ(SPAN - 0x1000u, page[0]);
    PASS();
}

TEST verdicts(void) {
    // one page: mapped now retries; mapped already is a report (the old rule went to the slow path,
    // which retried it forever); not mappable is the slow path's
    ASSERT_EQ(WL_XB_DSI_RETRY, wl_xb_dsi_verdict(false, 1, 0, false));
    ASSERT_EQ(WL_XB_DSI_IDLE, wl_xb_dsi_verdict(false, 2, 0, false));
    ASSERT_EQ(WL_XB_DSI_SLOW, wl_xb_dsi_verdict(false, 2, 0, true));
    ASSERT_EQ(WL_XB_DSI_SLOW, wl_xb_dsi_verdict(false, 0, 0, false));
    // two pages
    ASSERT_EQ(WL_XB_DSI_RETRY, wl_xb_dsi_verdict(true, 2, 1, false));
    ASSERT_EQ(WL_XB_DSI_RETRY, wl_xb_dsi_verdict(true, 1, 2, false));
    ASSERT_EQ(WL_XB_DSI_RETRY, wl_xb_dsi_verdict(true, 1, 0, false)); // the second a device: it faults next
    ASSERT_EQ(WL_XB_DSI_SLOW, wl_xb_dsi_verdict(true, 2, 0, false));  // the second needs I/O, or is not RAM
    ASSERT_EQ(WL_XB_DSI_SLOW, wl_xb_dsi_verdict(true, 0, 1, false));
    ASSERT_EQ(WL_XB_DSI_IDLE, wl_xb_dsi_verdict(true, 2, 2, false));
    ASSERT_EQ(WL_XB_DSI_SLOW, wl_xb_dsi_verdict(true, 2, 2, true));
    PASS();
}

// a PTE image as the table holds it: word 0, word 1, big-endian
static void pte_image(uint8_t pte[8], uint32_t w0, uint32_t w1) {
    for (unsigned i = 0; i < 4; i++) {
        pte[i] = (uint8_t)(w0 >> (24u - 8u * i));
        pte[4u + i] = (uint8_t)(w1 >> (24u - 8u * i));
    }
}

static uint32_t word1(const uint8_t pte[8]) {
    return (uint32_t)pte[4] << 24 | (uint32_t)pte[5] << 16 | (uint32_t)pte[6] << 8 | pte[7];
}

TEST rc_bytes(void) {
    const uint32_t w0 = 0x80A20001u, rpn = 0x12345000u, pp = 0x2u, r = 0x100u, c = 0x080u;
    uint8_t pte[8], before[8];
    pte_image(pte, w0, rpn | r | c | pp);
    memcpy(before, pte, sizeof pte);
    wl_xb_pte_clear_rc(pte, true, false);
    ASSERT_EQ(rpn | c | pp, word1(pte));
    ASSERT_EQ(0, memcmp(pte, before, 6)); // (word 0 and RPN's high bytes untouched)
    ASSERT_EQ(before[7], pte[7]);
    wl_xb_pte_clear_rc(pte, false, true);
    ASSERT_EQ(rpn | pp, word1(pte));
    pte_image(pte, w0, rpn | r | c | pp);
    wl_xb_pte_clear_rc(pte, true, true);
    ASSERT_EQ(rpn | pp, word1(pte));
    // the race the rule is for: R cleared while the processor sets C between the clear's load and
    // its store. The word written back loses that C; the byte store keeps it.
    pte_image(pte, w0, rpn | r | pp);
    uint32_t loaded = word1(pte);
    pte[WL_XB_PTE_C_BYTE] |= WL_XB_PTE_C_BIT; // (the processor's byte store of C)
    uint32_t word_way = loaded & ~r;
    ASSERT_EQ(0u, word_way & c);
    wl_xb_pte_clear_rc(pte, true, false);
    ASSERT_EQ(rpn | c | pp, word1(pte));
    PASS();
}

SUITE(dsi_plan) {
    RUN_TEST(widths);
    RUN_TEST(pages_across);
    RUN_TEST(verdicts);
    RUN_TEST(rc_bytes);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(dsi_plan);
    GREATEST_MAIN_END();
}
