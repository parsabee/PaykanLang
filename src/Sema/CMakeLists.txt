# paykan_sema -- static library for semantic analysis.

add_library(paykan_sema STATIC
    Sema.cpp
    SemaClass.cpp
    SemaImport.cpp
    SemaParamModes.cpp
    SemaResults.cpp
    SemaViewFn.cpp
    SemaViews.cpp
    SemaBorrows.cpp
    SemaErrors.cpp
    SemaTraits.cpp
    SemaTraitLists.cpp
    SemaStack.cpp
    SemaStruct.cpp
    SemaTypeQueries.cpp
    SemaEnum.cpp
    SemaLambda.cpp
    SemaVisibility.cpp
    SemaConcurrency.cpp
    SemaParSafe.cpp
    SemaRecursion.cpp
    SemaArchetypes.cpp
    NativeABI.cpp
)
target_link_libraries(paykan_sema
    PUBLIC  paykan_diag
            paykan_frontend
            paykan_modules
            paykan_pir
    PRIVATE paykan_ast_interchange
            paykan_compile_options
)
