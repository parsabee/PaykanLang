// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Checking a body on a fresh stack when the one in use runs low
// (detail::withStackForBody, SemaInternal.h).

#include "SemaInternal.h"
#include "TypeQueries.h"

#include <cstdint>

#if defined(__APPLE__) || defined(__linux__)
#include <pthread.h>
#define PAYKAN_STACK_BOUNDS 1
#endif

namespace paykan {
namespace sema {
namespace detail {

namespace {

#ifdef PAYKAN_STACK_BOUNDS
/// The lowest address of this thread's stack, found once for each thread;
/// 0 when the system does not say.
uintptr_t stackLow() {
  thread_local uintptr_t low = [] {
#if defined(__APPLE__)
    const auto high =
        reinterpret_cast<uintptr_t>(pthread_get_stackaddr_np(pthread_self()));
    const size_t size = pthread_get_stacksize_np(pthread_self());
    return high && size ? high - size : uintptr_t{0};
#else
    pthread_attr_t attr;
    if (pthread_getattr_np(pthread_self(), &attr) != 0)
      return uintptr_t{0};
    void *base = nullptr;
    size_t size = 0;
    const int got = pthread_attr_getstack(&attr, &base, &size);
    pthread_attr_destroy(&attr);
    return got == 0 ? reinterpret_cast<uintptr_t>(base) : uintptr_t{0};
#endif
  }();
  return low;
}

/// A body to check on a fresh stack, for a thread that waits for it.
struct Job {
  const std::function<bool()> *Fn;
  ast::TypeQueryScope *Queries; // the waiting thread's
  bool Ok = false;
};

void *runBody(void *arg) {
  auto *job = static_cast<Job *>(arg);
  ast::TypeQueryScope::Lent queries(job->Queries);
  job->Ok = (*job->Fn)();
  return nullptr;
}
#endif

} // namespace

bool withStackForBody(const std::function<bool()> &fn) {
#ifdef PAYKAN_STACK_BOUNDS
  // (The frame's own address, not a local's: AddressSanitizer may keep
  // locals on a stack of its own.)
  const auto here = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
  const uintptr_t low = stackLow();
  if (low && here > low && here - low < kBodyStack) {
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) == 0) {
      Job job{&fn, ast::TypeQueryScope::current()};
      pthread_t thread;
      const bool started = pthread_attr_setstacksize(&attr, kFreshStack) == 0 &&
                           pthread_create(&thread, &attr, runBody, &job) == 0;
      pthread_attr_destroy(&attr);
      // (This thread waits: the body's work is done on one thread at a
      // time, as it is without the switch.)
      if (started) {
        pthread_join(thread, nullptr);
        return job.Ok;
      }
    }
  }
#endif
  return fn();
}

} // namespace detail
} // namespace sema
} // namespace paykan
