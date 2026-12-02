# paykan_lowering -- AST -> PIR lowering (standard C++ only).  The single home
# of the ownership semantics every backend relies on.

add_library(paykan_lowering STATIC
    Lowering.cpp
    LoweringExpr.cpp
    LoweringMatch.cpp
    LoweringClass.cpp
    LoweringStruct.cpp
    LoweringEnum.cpp
    LoweringErrors.cpp
    LoweringClosure.cpp
    LoweringClone.cpp
    LoweringMem.cpp
    LoweringInout.cpp
    LoweringHolds.cpp
    LoweringMoveOut.cpp
    LoweringProgram.cpp
)
target_include_directories(paykan_lowering
    PUBLIC  ${CMAKE_SOURCE_DIR}/include
    # Runtime.h: the layouts the generated code reads directly (PaykanBuffer)
    PRIVATE ${PROJECT_SOURCE_DIR}/src/Runtime
)
target_link_libraries(paykan_lowering
    PUBLIC  paykan_sema
            paykan_pir
    PRIVATE paykan_compile_options
)
