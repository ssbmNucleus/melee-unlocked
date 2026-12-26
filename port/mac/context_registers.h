// Register access for the POSIX crash handlers (both hosts are x86-64).
#pragma once
#include <cstdint>
#ifdef __APPLE__
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif
inline uintptr_t mac_or_linux_rip(const ucontext_t* uc) {
#if defined(__APPLE__) && defined(__aarch64__)
  return arm_thread_state64_get_pc(uc->uc_mcontext->__ss);
#elif defined(__APPLE__)
  return uc->uc_mcontext->__ss.__rip;
#else
  return uc->uc_mcontext.gregs[REG_RIP];
#endif
}
#ifdef __APPLE__
inline uintptr_t mac_stack_pointer(const ucontext_t* uc) {
#ifdef __aarch64__
  return arm_thread_state64_get_sp(uc->uc_mcontext->__ss);
#else
  return uc->uc_mcontext->__ss.__rsp;
#endif
}
#endif
