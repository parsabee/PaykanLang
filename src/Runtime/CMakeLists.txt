# paykan_runtime: the C runtime linked into every compiled Paykan program.

add_library(paykan_runtime STATIC
    Object.c
    String.c
    Buffer.c
    Hash.c
    Tuple.c
    Type.c
    File.c
    Error.c
    Shared.c
    Stack.c
    IO.c
    Heap.c
    Atomic.c
    Mutex.c
)

target_include_directories(paykan_runtime
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
)

# Pure C: no RTTI / exception flags.
target_compile_options(paykan_runtime PRIVATE
    -Wall -Wextra -Wpedantic -Werror
    -std=c11
    $<$<CONFIG:Debug>:-g -O0>
    $<$<CONFIG:Release>:-O3>
)
