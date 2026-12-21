// SPDX-License-Identifier: MIT
// XAPI's fibers, native. A title links XAPI statically, so its ConvertThreadToFiber, CreateFiber,
// SwitchToFiber and DeleteFiber are the title's own code; xbox/tools/xdk_xapi.py finds them by the XDK's signatures
// and writes a binding (xapi_bind.c: `void sub_X(void)` per function, calling these, and the title config's
// manual_functions). XAPI's SwitchToFiber moves esp to the other fiber's stack and returns there, which recompiled
// code cannot do: each fiber made here runs on a host context of its own (xbox/runtime/thread.h, "Fibers").
//
// What the title sees stays XAPI's (WinBase.h of XDK 3911; xapilib's fiber.obj, the same from 3521 to 5849):
// GetCurrentFiber() is the TLS variable XapiCurrentFiber and GetFiberData() the first dword of the fiber it names, so
// the binding keeps both: a fiber is the 16 bytes at the top of its stack ([0] its parameter, [4] the stack's base,
// [8] its limit, [12] XAPI's saved esp: 0 here), the thread's own is XapiThreadFiberData in its TLS, and a switch
// writes XapiCurrentFiber and gives each fiber its own exception list (fs:[0]) as XAPI's does. Each function is
// called as the title's stdcall function: its arguments on the guest stack, its result in eax, its arguments popped.
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t build;             // the XDK whose signatures placed the functions
    uint32_t tls_index;         // VA of the image's _tls_index (the TLS block: [fs:[4] + _tls_index * 4])
    uint32_t current_fiber;     // XapiCurrentFiber's offset in the TLS block
    uint32_t thread_fiber_data; // XapiThreadFiberData's (0xFFFFFFFF: ConvertThreadToFiber not found)
} WlXbXapiFibers;

// LPVOID ConvertThreadToFiber(LPVOID lpParameter)
void wl_xapi_ConvertThreadToFiber(const WlXbXapiFibers *b);
// LPVOID CreateFiber(DWORD dwStackSize, LPFIBER_START_ROUTINE lpStartAddress, LPVOID lpParameter)
void wl_xapi_CreateFiber(const WlXbXapiFibers *b);
// VOID SwitchToFiber(LPVOID lpFiber)
void wl_xapi_SwitchToFiber(const WlXbXapiFibers *b);
// VOID DeleteFiber(LPVOID lpFiber)
void wl_xapi_DeleteFiber(const WlXbXapiFibers *b);

// Fibers made, switches, fibers deleted (a test's and the log's)
typedef struct {
    uint32_t made, switches, deleted, live;
} WlXbXapiFiberStats;
void wl_xapi_fiber_stats(WlXbXapiFiberStats *out);

#ifdef __cplusplus
}
#endif
