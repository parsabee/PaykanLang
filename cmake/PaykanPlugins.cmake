# Plugin options and helpers.
#
# A plugin (a backend) is a static library that registers
# itself with the core's plugin registry from a static initialiser
# (include/paykan/Registry.h).  Nothing references that initialiser, so a
# plugin library must be linked into an executable WHOLE, or the linker drops
# it.  paykan_add_plugin() records a plugin target; paykan_link_plugins()
# links every recorded plugin into an executable that way.
#
# Provides:
#   PAYKAN_BACKENDS           -- cache list of backends to build
#   PAYKAN_DEFAULT_BACKEND    -- the backend used when --backend is absent
#   PAYKAN_NEEDS_LLVM         -- TRUE: the mlir backend depends on LLVM ...
#   PAYKAN_NEEDS_MLIR         -- ... and on MLIR
#   paykan_add_plugin(<target>)
#   paykan_link_plugins(<target>)

# -- Backends -----------------------------------------------------------------
# The in-tree backend is `mlir` (docs/design/mlir-backend.md): PIR through
# MLIR to LLVM (the JIT, native objects and executables, --emit-llvm) and to
# C (--emit-c).  It depends on LLVM 22 with MLIR, which a configure finds
# (-DLLVM_DIR) or downloads (cmake/LLVMSetup.cmake).  Always built and the
# default; other backends are plugins, built against an installed Paykan
# (docs/writing-a-backend.md).  The c and llvm backends it replaced are
# accepted in the list for old build directories and scripts, and stand for
# it.
set(PAYKAN_KNOWN_BACKENDS mlir)
set(PAYKAN_BACKENDS "mlir" CACHE STRING
    "Semicolon-separated list of backends to build (available: ${PAYKAN_KNOWN_BACKENDS}; mlir is always built and is the default)")

set(_paykan_backends "")
foreach(be IN LISTS PAYKAN_BACKENDS)
    if(be STREQUAL "c" OR be STREQUAL "llvm")
        message(WARNING "PAYKAN_BACKENDS: the ${be} backend was replaced by "
                        "mlir, which emits both C and LLVM IR: building mlir")
        set(be mlir)
    elseif(NOT be IN_LIST PAYKAN_KNOWN_BACKENDS)
        message(FATAL_ERROR "Unknown backend '${be}' in PAYKAN_BACKENDS (available: ${PAYKAN_KNOWN_BACKENDS})")
    endif()
    list(APPEND _paykan_backends ${be})
endforeach()
list(APPEND _paykan_backends mlir)
list(REMOVE_DUPLICATES _paykan_backends)
set(PAYKAN_BACKENDS "${_paykan_backends}")

set(PAYKAN_DEFAULT_BACKEND mlir)
set(PAYKAN_NEEDS_LLVM TRUE)
set(PAYKAN_NEEDS_MLIR TRUE)
message(STATUS "Backends: ${PAYKAN_BACKENDS} (default: ${PAYKAN_DEFAULT_BACKEND})")

# -- Helpers ------------------------------------------------------------------
define_property(GLOBAL PROPERTY PAYKAN_PLUGIN_TARGETS
    BRIEF_DOCS "Plugin libraries to link whole into every paykan executable")
set_property(GLOBAL PROPERTY PAYKAN_PLUGIN_TARGETS "")

# Record <target> as a plugin library.
function(paykan_add_plugin target)
    set_property(GLOBAL APPEND PROPERTY PAYKAN_PLUGIN_TARGETS ${target})
endfunction()

# Link every recorded plugin library whole into <target> (an executable), so
# their static registrations run at startup.
function(paykan_link_plugins target)
    get_property(plugins GLOBAL PROPERTY PAYKAN_PLUGIN_TARGETS)
    foreach(plugin IN LISTS plugins)
        target_link_libraries(${target} PRIVATE
            "$<LINK_LIBRARY:WHOLE_ARCHIVE,${plugin}>")
    endforeach()
endfunction()
