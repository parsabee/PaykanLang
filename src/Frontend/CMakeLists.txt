# paykan_frontend -- the ParserDriver facade that reads a file, wires the
# diagnostics and parses it (include/ParserDriver.h), and the limits and
# shared diagnostics of include/paykan/Frontend.h.

add_library(paykan_frontend STATIC
    ParserDriver.cpp
)

target_include_directories(paykan_frontend
    PUBLIC ${PROJECT_SOURCE_DIR}/include
)

target_link_libraries(paykan_frontend
    PUBLIC  paykan_ast
            paykan_diag
            paykan_frontend_recursive_descent
    PRIVATE paykan_compile_options
)
