// SPDX-License-Identifier: MIT
// XAPI's fibers, native (xapi_fiber.h).
#include "xbox/kernel/xapi_fiber.h"

#include <stdlib.h>

#include "wl/platform/platform.h"
#include "xbox/runtime/mem.h"
#include "xbox/runtime/page_census.h"
#include "xbox/runtime/regs.h"
#include "xbox/runtime/thread.h"

#define TAG "xapi"
#define FIBERS_MAX 64u
#define XBE_STACK_COMMIT 0x00010130u // the image header's SizeOfStackCommit (base 0x10000 + 0x130): CreateFiber's 0
#define FIBER_STACK_MIN 0x3000u      // XAPI's least fiber stack
#define FIBER_BYTES 0x10u            // the fiber: the top 16 bytes of its stack

typedef struct {
    uint32_t va;        // the guest's fiber (0: a free slot)
    uint32_t start;     // a made fiber's routine and parameter
    uint32_t param;
    uint32_t reserve;   // its stack's reservation (0: the thread's own fiber)
    uint32_t seh;       // its exception list (fs:[0]) while it is not running
    WlXbFiber *rt;      // the runtime's
} XapiFiber;

static XapiFiber s_fibers[FIBERS_MAX]; // (the guest lock held: every call is the title's)
static WlXbXapiFiberStats s_stats;

static uint32_t arg(uint32_t n) {
    return wl_xb_rd32(g_esp + 4u + 4u * n); // ([esp]: the return address)
}

// stdcall: the return address and `argc` arguments popped, `v` in eax
static void ret(uint32_t argc, uint32_t v) {
    g_esp += 4u + 4u * argc;
    g_eax = v;
}

static uint32_t tls_block(const WlXbXapiFibers *b) {
    // (SwitchToFiber's: mov edx, [_tls_index]; mov ecx, fs:[4]; mov edx, [ecx + edx * 4])
    return wl_xb_rd32(wl_xb_rd32(g_fs_base + 4u) + 4u * wl_xb_rd32(b->tls_index));
}

static XapiFiber *find(uint32_t va) {
    for (uint32_t i = 0; i < FIBERS_MAX; i++) {
        if (s_fibers[i].va == va && va != 0) {
            return &s_fibers[i];
        }
    }
    return NULL;
}

static XapiFiber *slot(uint32_t va) {
    XapiFiber *x = find(va);
    for (uint32_t i = 0; i < FIBERS_MAX && x == NULL; i++) {
        if (s_fibers[i].va == 0) {
            x = &s_fibers[i];
            *x = (XapiFiber){.va = va};
        }
    }
    return x;
}

// The thread's own fiber, `va` (its record made when the thread first converts or switches)
static XapiFiber *root_of(uint32_t va) {
    XapiFiber *x = slot(va);
    if (x != NULL && x->rt == NULL) {
        x->rt = wl_xb_fiber_root();
        if (x->rt == NULL) {
            x->va = 0;
            return NULL;
        }
        s_stats.live++;
    }
    return x;
}

void wl_xapi_ConvertThreadToFiber(const WlXbXapiFibers *b) {
    uint32_t param = arg(0);
    uint32_t tls = tls_block(b);
    uint32_t f = b->thread_fiber_data != 0xFFFFFFFFu ? tls + b->thread_fiber_data : 0;
    if (f == 0) {
        WL_LOG_E(TAG, "ConvertThreadToFiber: the binding has no XapiThreadFiberData");
        ret(1, 0);
        return;
    }
    wl_xb_wr32(f + 0u, param);
    wl_xb_wr32(f + 4u, wl_xb_rd32(wl_xb_rd32(g_fs_base + 0x28u) + 0x1Cu)); // KTHREAD.StackBase
    wl_xb_wr32(f + 8u, 0);
    wl_xb_wr32(tls + b->current_fiber, f);
    if (root_of(f) == NULL) {
        WL_LOG_E(TAG, "ConvertThreadToFiber: no room for a fiber");
    }
    ret(1, f);
}

// A made fiber's first turn, on its host thread: its routine on its own stack (XAPI's XapiFiberStartup: the
// exception list empty, the routine called with the fiber's parameter; its return ends the thread)
static void fiber_start(WlXbFiber *f, void *user) {
    (void)f;
    XapiFiber *x = user;
    uint32_t start = x->start, param = x->param, va = x->va;
    g_esp = va - 8u;
    wl_xb_wr32(g_fs_base, 0xFFFFFFFFu);
    bool found = false;
    (void)wl_xb_call_guest(start, 1, &param, &found);
    WL_LOG_W(TAG, "fiber 0x%08x: its routine 0x%08x %s: the thread ends", (unsigned)va, (unsigned)start,
             found ? "returned" : "is not code");
}

void wl_xapi_CreateFiber(const WlXbXapiFibers *b) {
    (void)b;
    uint32_t bytes = arg(0), start = arg(1), param = arg(2);
    if (bytes == 0) {
        bytes = wl_xb_rd32(XBE_STACK_COMMIT);
    }
    if (bytes < FIBER_STACK_MIN) {
        bytes = FIBER_STACK_MIN;
    }
    bytes = (bytes + WL_XB_PAGE - 1u) & ~(uint32_t)(WL_XB_PAGE - 1u);
    // the stack where guest stacks go (recompiled code reaches esp + disp without the address map: below
    // 0x10000000, wl_xb_thread_setup_guest), a guard page below it
    uint32_t va = 0;
    XapiFiber *x = NULL;
    if (wl_xb_va_reserve(&va, bytes + WL_XB_PAGE, 0x0C000000u, WL_XB_PROT_READWRITE) == WL_OK) {
        if ((uint64_t)va + bytes + WL_XB_PAGE <= 0x10000000u &&
            wl_xb_va_commit(va + WL_XB_PAGE, bytes, WL_XB_PROT_READWRITE) == WL_OK) {
            wl_xb_census_alloc(WL_XB_CA_STACK, va + WL_XB_PAGE, bytes, 0);
            uint32_t top = va + WL_XB_PAGE + bytes, f = top - FIBER_BYTES;
            x = slot(f);
            if (x != NULL) {
                x->start = start;
                x->param = param;
                x->reserve = va;
                // (a recompiled frame is a C frame of about twice the guest's bytes, as a guest thread's host stack)
                size_t host = (size_t)bytes * 2u;
                x->rt = wl_xb_fiber_make(fiber_start, x, host > (256u << 10) ? (256u << 10) : host);
                if (x->rt == NULL) {
                    x->va = 0;
                    x = NULL;
                } else {
                    wl_xb_wr32(f + 0u, param);
                    wl_xb_wr32(f + 4u, top);
                    wl_xb_wr32(f + 8u, top - bytes);
                    wl_xb_wr32(f + 12u, 0);
                }
            }
        }
        if (x == NULL) {
            wl_xb_va_release(va, NULL);
        }
    }
    if (x == NULL) {
        WL_LOG_E(TAG, "CreateFiber(%u bytes, 0x%08x): no memory", (unsigned)bytes, (unsigned)start);
        ret(3, 0);
        return;
    }
    s_stats.made++;
    s_stats.live++;
    WL_LOG_I(TAG, "CreateFiber(%u bytes, 0x%08x, 0x%08x) -> 0x%08x", (unsigned)bytes, (unsigned)start,
             (unsigned)param, (unsigned)x->va);
    ret(3, x->va);
}

void wl_xapi_SwitchToFiber(const WlXbXapiFibers *b) {
    uint32_t to_va = arg(0);
    ret(1, g_eax); // (popped before the registers are kept: the fiber resumes past its call)
    XapiFiber *to = find(to_va);
    if (to == NULL || to->rt == NULL) {
        WL_LOG_E(TAG, "SwitchToFiber(0x%08x): not a fiber", (unsigned)to_va);
        return;
    }
    uint32_t tls = tls_block(b);
    uint32_t from_va = wl_xb_rd32(tls + b->current_fiber);
    XapiFiber *from = find(from_va);
    if (wl_xb_fiber_current() == NULL || from == NULL) {
        from = root_of(from_va != 0 ? from_va : tls + b->thread_fiber_data); // (it never converted: its own is made)
        if (from == NULL) {
            WL_LOG_E(TAG, "SwitchToFiber(0x%08x): no room for the thread's fiber", (unsigned)to_va);
            return;
        }
    }
    if (to == from) {
        return;
    }
    s_stats.switches++;
    from->seh = wl_xb_rd32(g_fs_base);
    wl_xb_wr32(tls + b->current_fiber, to_va);
    wl_xb_fiber_switch(to->rt);
    wl_xb_wr32(g_fs_base, from->seh); // (its turn again: XapiCurrentFiber written by the switch that gave it)
}

void wl_xapi_DeleteFiber(const WlXbXapiFibers *b) {
    (void)b;
    uint32_t va = arg(0);
    ret(1, g_eax);
    XapiFiber *x = find(va);
    if (x == NULL) {
        WL_LOG_W(TAG, "DeleteFiber(0x%08x): not a fiber", (unsigned)va);
        return;
    }
    if (x->rt == wl_xb_fiber_current()) {
        // (Win32: deleting the running fiber ends the thread)
        WL_LOG_W(TAG, "DeleteFiber(0x%08x): the running fiber: the thread ends", (unsigned)va);
        wl_xb_thread_exit(0);
    }
    if (x->reserve == 0) {
        return; // the thread's own fiber (its TLS): nothing to give back
    }
    if (!wl_xb_fiber_destroy(x->rt)) {
        WL_LOG_W(TAG, "DeleteFiber(0x%08x): not ended", (unsigned)va);
        return;
    }
    wl_xb_va_release(x->reserve, NULL);
    *x = (XapiFiber){0};
    s_stats.deleted++;
    s_stats.live--;
}

void wl_xapi_fiber_stats(WlXbXapiFiberStats *out) {
    *out = s_stats;
}
