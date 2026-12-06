// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Paykan runtime — errors (Runtime.h, "Errors"): what a C library failure
// means to the standard library's ::error (stdlib/error.pkn), whose Status is
// a value the Paykan code makes from these.

#include "Runtime.h"
#include "RuntimeInternal.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

int64_t Paykan_error_code(int64_t err) {
  switch (err) {
  case ENOENT:
    return PAYKAN_ERROR_NOT_FOUND;
  case EACCES:
  case EPERM:
    return PAYKAN_ERROR_PERMISSION_DENIED;
  case EEXIST:
    return PAYKAN_ERROR_ALREADY_EXISTS;
  case EINVAL:
  case EBADF: // a file not open for the operation, or closed
    return PAYKAN_ERROR_INVALID_ARGUMENT;
  case EISDIR:
    return PAYKAN_ERROR_IS_A_DIRECTORY;
  case ENOTDIR:
    return PAYKAN_ERROR_NOT_A_DIRECTORY;
  case EMFILE:
  case ENFILE:
    return PAYKAN_ERROR_TOO_MANY_OPEN_FILES;
  case ENOSPC:
    return PAYKAN_ERROR_NO_SPACE;
  case EROFS:
    return PAYKAN_ERROR_READ_ONLY;
  case EBUSY:
    return PAYKAN_ERROR_BUSY;
  case EINTR:
    return PAYKAN_ERROR_INTERRUPTED;
  case EAGAIN:
#if EWOULDBLOCK != EAGAIN
  case EWOULDBLOCK:
#endif
    return PAYKAN_ERROR_WOULD_BLOCK;
  case EPIPE:
    return PAYKAN_ERROR_BROKEN_PIPE;
  case ETIMEDOUT:
    return PAYKAN_ERROR_TIMED_OUT;
  case ENOMEM:
    return PAYKAN_ERROR_OUT_OF_MEMORY;
  case ENOSYS:
  case ENOTSUP:
#if EOPNOTSUPP != ENOTSUP
  case EOPNOTSUPP:
#endif
    return PAYKAN_ERROR_UNSUPPORTED;
  case EIO:
    return PAYKAN_ERROR_IO;
  default:
    return PAYKAN_ERROR_OTHER;
  }
}

PaykanShared *Paykan_error_text(int64_t err) {
  // strerror takes an int: a value outside it is no errno, and its text is
  // its own number, not that of the int it would be truncated to.  0 is no
  // errno either, and C's text for it differs by platform ("Success",
  // "Undefined error: 0"): a Status made from 0 says the same everywhere.
  if (err == 0 || err < INT_MIN || err > INT_MAX) {
    char text[40];
    int n = snprintf(text, sizeof text, "Unknown error %lld", (long long)err);
    return PaykanShared_new((PaykanObject *)PaykanString_new(text, n));
  }
  // strerror's text may live in one buffer: a `parallel for` body may get
  // here from several threads (Sema: isParSafeNative).
  static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
  pthread_mutex_lock(&lock);
  const char *text = strerror((int)err);
  PaykanString *copy = PaykanString_new(text, (int64_t)strlen(text));
  pthread_mutex_unlock(&lock);
  return PaykanShared_new((PaykanObject *)copy);
}
