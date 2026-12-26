/* Shared between the shim's own translation units. Game code never includes this. */
#ifndef MU_SHIM_H
#define MU_SHIM_H

#include "mu_host.h"
#include <stddef.h>

extern const MuHostApi* mu_host;

/* From the host's C runtime. Declared here because the game's own library (MSL) has no vsnprintf, and
 * the host's stdio.h collides with the game's. */
int vsnprintf(char* buffer, __SIZE_TYPE__ size, const char* format, __builtin_va_list args);

/* The retrace the host drives: runs the game's VI callbacks and its alarms. */
void mu_vi_retrace(void);
/* Interrupts, which the game uses as a critical section around its own data. While they are off
 * the shim defers anything the host would deliver. */
int mu_interrupts_enabled(void);
void mu_deliver_pending(void);
/* Queues fn(a, b) to run as an interrupt would, the next time interrupts are on. */
typedef void (*MuEventFn)(void* a, intptr_t b);
void mu_post(MuEventFn fn, void* a, intptr_t b);
/* One trip to the host, then whatever it delivered. Every wait in the shim goes through this. */
void mu_poll(void);

/* Audio DMA accepts physical, cached, or uncached console addresses. Turn
 * them all into the cached console address before recovering the host pointer. */
static inline void* mu_mem_ptr(unsigned int addr)
{
    if (addr < 0x40000000u || addr >= 0xC0000000u)
        addr = 0x80000000u | (addr & 0x3FFFFFFFu);
#ifdef MU_NATIVE_MAC_ARM64
    return (void*) MU_Z(addr);
#else
    return (void*) (uintptr_t) addr;
#endif
}

#endif
