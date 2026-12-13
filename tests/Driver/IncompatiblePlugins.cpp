// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// A test-only plugin for the paykan_incompatible_plugins driver
// (tests/CMakeLists.txt): a backend that claims to be built with PaykanLang
// 0.0.9, a version this toolchain does not accept, as if compiled against the
// installed headers of another release.  The driver must list it as
// incompatible, refuse to select it (exit 2), and never instantiate it: its
// factory aborts the process.

#include "paykan/Backend.h"

#include <cstdio>
#include <cstdlib>
#include <memory>

namespace {

[[noreturn]] void instantiated(const char *what) {
  std::fprintf(stderr, "test plugin: instantiated the incompatible %s\n", what);
  std::abort();
}

std::unique_ptr<paykan::backend::Backend> createOldBackend() {
  instantiated("backend");
}

} // namespace

// What the registration macro records is PAYKAN_PLUGIN_BUILD_VERSION of the
// headers at the point of registration; a plugin compiled against
// PaykanLang 0.0.9's headers would see this.
#undef PAYKAN_PLUGIN_BUILD_VERSION
#define PAYKAN_PLUGIN_BUILD_VERSION "0.0.9"

PAYKAN_REGISTER_BACKEND(old_backend, "old-backend", &createOldBackend);
