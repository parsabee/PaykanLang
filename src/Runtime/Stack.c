// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Paykan runtime — the stack guard (Runtime.h, "Stack guard").  A call that
// goes too deep, which an endless recursion always does, reads or writes the
// page under the stack: the system faults the program (SIGSEGV, or SIGBUS on
// macOS for some mappings) and it dies with no word of what happened.  The
// handler here writes one line for a fault in or just below the stack and
// lets the program die as it would have, so nothing else changes: the exit
// status is the signal's, and a fault anywhere else says nothing extra.
//
// Installed by a program's entry point, before its `main` runs, on the one
// thread the runtime has.  The handler runs on a stack of its own
// (sigaltstack): the program's is full, which is the whole point.  Only
// write() is called from it, which is the one way to print that a signal
// handler may take.

// sigaltstack, sigaction and the thread's stack bounds are POSIX (the bounds
// through each system's own call), declared by the feature-test macro the
// headers read.
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
// NOLINTNEXTLINE(bugprone-reserved-identifier)
#define _DARWIN_C_SOURCE 1 // pthread_get_stackaddr_np
#elif defined(__unix__) && !defined(_POSIX_C_SOURCE)
// NOLINTNEXTLINE(bugprone-reserved-identifier)
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__linux__) && !defined(_GNU_SOURCE)
// NOLINTNEXTLINE(bugprone-reserved-identifier)
#define _GNU_SOURCE 1 // pthread_getattr_np
#endif

#include "Runtime.h"

// A sanitizer handles the fault itself, and says more about it than this
// can: its handler stays.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PAYKAN_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) ||     \
    __has_feature(memory_sanitizer)
#define PAYKAN_SANITIZED 1
#endif
#endif

#if (defined(__unix__) || defined(__APPLE__)) && !defined(PAYKAN_SANITIZED)

#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

/// The thread's stack, read where reading it is safe (install time).  A
/// frame of its own may put the fault below Low, by as much as the frame is
/// big, so a fault within kBelow of it is the stack's too; a program whose
/// own pointer is wrong by about that much is rare, and all it loses is one
/// line that does not apply.
static uintptr_t Low;
static uintptr_t High;
static const uintptr_t kBelow = (uintptr_t)1 << 20;

/// What a stack overflow prints.  Written as it is: a handler may call
/// write(), and nothing that formats.
static const char kMessage[] =
    "paykan: stack overflow: a call went too deep (an endless recursion?)\n";

static void on_fault(int sig, siginfo_t *info, void *uc) {
  (void)sig;
  (void)uc;
  const uintptr_t at = (uintptr_t)(info ? info->si_addr : NULL);
  if (High && at < High && at + kBelow >= Low) {
    ssize_t n = write(STDERR_FILENO, kMessage, sizeof(kMessage) - 1);
    (void)n; // nothing to do about a stderr that will not take it
  }
  // SA_RESETHAND put the default action back before this ran: returning
  // runs the faulting instruction again, and the program dies of the signal
  // exactly as it did before the handler was there.
}

void Paykan_stack_guard_install(void) {
  static int done = 0;
  if (done)
    return;
  done = 1;

  // The thread's stack, by the call each system has for it.
#if defined(__APPLE__)
  void *high = pthread_get_stackaddr_np(pthread_self()); // the top
  size_t size = pthread_get_stacksize_np(pthread_self());
  if (!high || !size)
    return;
  High = (uintptr_t)high;
  Low = High - size;
#elif defined(__linux__)
  pthread_attr_t attr;
  if (pthread_getattr_np(pthread_self(), &attr) != 0)
    return;
  void *low = NULL;
  size_t size = 0;
  const int got = pthread_attr_getstack(&attr, &low, &size);
  pthread_attr_destroy(&attr);
  if (got != 0 || !low || !size)
    return;
  Low = (uintptr_t)low;
  High = Low + size;
#else
  return; // no way to ask: the fault is left as it was
#endif

  // A stack for the handler, which the program's full one cannot hold.
  // SIGSTKSZ is not a constant everywhere, so the stack is allocated; it is
  // never freed, since the handler is there for as long as the program is,
  // and it is libc's own malloc, not the runtime's, so the heap statistics
  // (PAYKAN_TRACK_HEAP) do not count it.
  const size_t guard_size = (size_t)SIGSTKSZ + (size_t)16384;
  void *guard = malloc(guard_size);
  if (!guard) {
    High = 0; // no handler, so no claim about a fault
    return;
  }
  stack_t alt;
  alt.ss_sp = guard;
  alt.ss_size = guard_size;
  alt.ss_flags = 0;
  if (sigaltstack(&alt, NULL) != 0) {
    free(guard);
    High = 0;
    return;
  }

  struct sigaction sa;
  sigemptyset(&sa.sa_mask);
  sa.sa_sigaction = on_fault;
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
  // SIGBUS too: macOS reports some faults as one.
  (void)sigaction(SIGSEGV, &sa, NULL);
  (void)sigaction(SIGBUS, &sa, NULL);
}

#else

void Paykan_stack_guard_install(void) {}

#endif
