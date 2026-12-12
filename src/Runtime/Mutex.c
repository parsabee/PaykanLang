// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// The concurrency prototype's `mutex T` cell (docs/design/concurrency.md,
// "`mutex` and `lock` blocks"): one heap object holding an object's box behind
// a mutex, which a `lock` block takes for its length.  Counted atomically,
// as the atomic cell is (Atomic.c); its contents are plain, under the mutex.

#include "Runtime.h"
#include "RuntimeInternal.h"

#include <pthread.h>

typedef struct PaykanMutex {
  PaykanMethod *vtable; // points to PaykanMutex_vtable
  int32_t strong;       // object header (see PaykanObject)
  int32_t weak;
  pthread_mutex_t mutex;
  PaykanShared *payload; // the contents, owned by the cell
} PaykanMutex;

static void PaykanMutex_destroy(PaykanObject *self) {
  PaykanMutex *c = (PaykanMutex *)self;
  Paykan_release(c->payload);
  pthread_mutex_destroy(&c->mutex);
}

static PaykanShared *PaykanMutex_toString(PaykanObject *self) {
  (void)self;
  return PaykanShared_new((PaykanObject *)PaykanString_new("mutex", 5));
}

/// Two handles are equal when they name the same cell.
static int64_t PaykanMutex_equals(PaykanObject *self, PaykanShared *other,
                                  uint64_t owned) {
  PaykanObject *o = Paykan_equals_unbox_other(other);
  int64_t result = o && self == o;
  return Paykan_equals_drop_other(other, owned, result);
}

PaykanMethod PaykanMutex_vtable[PAYKAN_OBJECT_SLOTS] = {
    [PAYKAN_SLOT_DESTROY] = (PaykanMethod)PaykanMutex_destroy,
    [PAYKAN_SLOT_TO_STRING] = (PaykanMethod)PaykanMutex_toString,
    [PAYKAN_SLOT_EQUALS] = (PaykanMethod)PaykanMutex_equals,
    [PAYKAN_SLOT_WALK] = (PaykanMethod)PaykanObject_walk,
    [PAYKAN_SLOT_PARENT] = (PaykanMethod)PaykanObject_parent,
};

PaykanShared *PaykanMutex_new(PaykanShared *payload) {
  PaykanMutex *c = (PaykanMutex *)Paykan_malloc(sizeof(PaykanMutex));
  c->vtable = PaykanMutex_vtable;
  c->strong = PAYKAN_REF_ATOMIC + 1;
  c->weak = 0;
  if (pthread_mutex_init(&c->mutex, NULL) != 0)
    Paykan_runtime_panic("cannot create a lock");
  c->payload = payload;
  return (PaykanShared *)c;
}

// The cells whose mutex this thread holds, innermost last.  A `lock` block
// takes no other lock: the compiler checks that of what the block calls
// and of every `__deinit__`, which runs where a block lets go of an object
// (Sema's par-safe pass).  This is the backstop for code it did not check,
// a native's or an older module's.  Of another cell, the lock is taken as
// any is.  Of a cell the thread holds already, it would wait for ever for
// itself: that is a panic, where the program stopped answering.  (The cells
// past the first kHeldCells are held without being remembered.)
enum { kHeldCells = 8 };
static _Thread_local PaykanMutex *g_held[kHeldCells];
static _Thread_local int g_held_count;

void *PaykanMutex_lock(PaykanObject *cell) {
  PaykanMutex *c = (PaykanMutex *)cell;
  for (int i = 0; i < g_held_count && i < kHeldCells; ++i)
    if (g_held[i] == c)
      Paykan_runtime_panic("lock taken twice: code that a 'lock' block ran "
                           "locks the cell the block holds, and would wait "
                           "for ever");
  if (pthread_mutex_lock(&c->mutex) != 0)
    Paykan_runtime_panic("cannot take a lock");
  if (g_held_count < kHeldCells)
    g_held[g_held_count] = c;
  ++g_held_count;
  return &c->payload;
}

void PaykanMutex_unlock(PaykanObject *cell) {
  PaykanMutex *c = (PaykanMutex *)cell;
  // (Blocks end innermost first.)
  --g_held_count;
  if (pthread_mutex_unlock(&c->mutex) != 0)
    Paykan_runtime_panic("cannot release a lock");
}
