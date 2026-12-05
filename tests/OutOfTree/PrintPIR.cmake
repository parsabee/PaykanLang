# Loadable plugins against an installed PaykanLang, as CI's install job
# checks them: install this build tree to a scratch prefix, build the
# plain-C src/Backends/PrintPIR backend against it with find_package(Paykan)
# (docs/writing-a-backend.md), and load it into the INSTALLED `paykan`, with
# no rebuild of PaykanLang:
#   - with --plugin=<file>, and from $PAYKAN_PLUGIN_PATH: listed with its
#     file, compatible, and its output is exactly `paykan --emit-pir`;
#   - after `cmake --install` of the plugin into the installation's plugin
#     directory, with the plugin's build tree deleted: found by itself.
# Then the C example frontend (src/Frontends/ASTText) and the advanced
# static path (tests/OutOfTree/static-driver).
#
# Run as a ctest (tests/CMakeLists.txt, PrintPIROutOfTree):
#   cmake -DPAYKAN_BUILD_DIR=... -DPAYKAN_SOURCE_DIR=... -DWORK_DIR=...
#         -DGENERATOR=... [-DLLVM_DIR=...]
#         [-DCMAKE_C_COMPILER=... -DCMAKE_CXX_COMPILER=...]
#         -P tests/OutOfTree/PrintPIR.cmake
cmake_minimum_required(VERSION 3.24)

foreach(var PAYKAN_BUILD_DIR PAYKAN_SOURCE_DIR WORK_DIR GENERATOR)
    if(NOT DEFINED ${var})
        message(FATAL_ERROR "PrintPIR.cmake: ${var} is not set")
    endif()
endforeach()

set(prefix ${WORK_DIR}/install)
set(home ${WORK_DIR}/home)
file(REMOVE_RECURSE ${WORK_DIR})
file(MAKE_DIRECTORY ${home})

# Run a command; fails the test unless it exits 0.  STEP_OUTPUT is its
# stdout.  `paykan` runs see only the plugins the step names: a scratch
# $HOME, no $PAYKAN_PLUGIN_PATH unless given in ENV.
function(run_step what)
    cmake_parse_arguments(ARG "" "" "ENV;COMMAND" ${ARGN})
    execute_process(
        COMMAND ${CMAKE_COMMAND} -E env --unset=PAYKAN_NO_PLUGINS
                --unset=PAYKAN_PLUGIN_PATH HOME=${home} ${ARG_ENV}
                ${ARG_COMMAND}
        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${what} failed (${rc}):\n${out}\n${err}")
    endif()
    set(STEP_OUTPUT "${out}" PARENT_SCOPE)
endfunction()

run_step("install" COMMAND ${CMAKE_COMMAND} --install ${PAYKAN_BUILD_DIR} --prefix ${prefix})
set(paykan ${prefix}/bin/paykan)
file(GLOB plugin_dir LIST_DIRECTORIES true "${prefix}/lib*/paykan/plugins/*")
list(LENGTH plugin_dir n)
if(NOT n EQUAL 1 OR NOT IS_DIRECTORY "${plugin_dir}")
    message(FATAL_ERROR "the installation has no plugin directory: '${plugin_dir}'")
endif()
if(NOT EXISTS ${prefix}/include/paykan/plugin_api.h)
    message(FATAL_ERROR "the installation has no include/paykan/plugin_api.h")
endif()

# Installed again over itself, the standard library keeps its modules and
# loses one it no longer has (a module removed since, as ::result was).
file(GLOB stdlib_dir LIST_DIRECTORIES true "${prefix}/lib*/paykan/stdlib/*")
list(LENGTH stdlib_dir n)
if(NOT n EQUAL 1 OR NOT EXISTS "${stdlib_dir}/error.pkm")
    message(FATAL_ERROR "the installation has no standard library: '${stdlib_dir}'")
endif()
file(WRITE ${stdlib_dir}/removed.pkm "")
run_step("install again" COMMAND ${CMAKE_COMMAND} --install ${PAYKAN_BUILD_DIR} --prefix ${prefix})
if(EXISTS ${stdlib_dir}/removed.pkm OR NOT EXISTS ${stdlib_dir}/error.pkm)
    message(FATAL_ERROR "installing over the standard library kept a removed "
                        "module or lost one of its own: '${stdlib_dir}'")
endif()

set(configure_args -G ${GENERATOR} -DCMAKE_PREFIX_PATH=${prefix} -DCMAKE_BUILD_TYPE=Debug)
foreach(var LLVM_DIR CMAKE_C_COMPILER CMAKE_CXX_COMPILER)
    if(${var})
        list(APPEND configure_args -D${var}=${${var}})
    endif()
endforeach()

set(sample ${PAYKAN_SOURCE_DIR}/samples/codegen/01_literals.pkn)
run_step("paykan --emit-pir" COMMAND ${paykan} --emit-pir ${sample})
set(expected_pir "${STEP_OUTPUT}")

# -- print-pir (C) -------------------------------------------------------------
set(build ${WORK_DIR}/print-pir)
run_step("configure src/Backends/PrintPIR"
    COMMAND ${CMAKE_COMMAND} -S ${PAYKAN_SOURCE_DIR}/src/Backends/PrintPIR -B ${build}
            ${configure_args})
run_step("build src/Backends/PrintPIR" COMMAND ${CMAKE_COMMAND} --build ${build})
file(GLOB module "${build}/libpaykan_backend_print_pir.*")
if(NOT module)
    message(FATAL_ERROR "src/Backends/PrintPIR built no libpaykan_backend_print_pir")
endif()

# 1. --plugin=<file>.
run_step("paykan --plugin --list-backends"
    COMMAND ${paykan} --no-plugins --plugin=${module} --list-backends)
string(FIND "${STEP_OUTPUT}" "\nprint-pir: prints the Paykan IR [${module}]\n" at)
if(at EQUAL -1)
    message(FATAL_ERROR "print-pir is not listed with its file:\n${STEP_OUTPUT}")
endif()
run_step("paykan --plugin --version"
    COMMAND ${paykan} --no-plugins --plugin=${module} --version)
if(NOT STEP_OUTPUT MATCHES "\nbackend print-pir \\(built with PaykanLang [^,\n]+, compatible\\): prints the Paykan IR \\[")
    message(FATAL_ERROR "print-pir is not listed as compatible:\n${STEP_OUTPUT}")
endif()
run_step("paykan --plugin --backend=print-pir --emit-source"
    COMMAND ${paykan} --no-plugins --plugin=${module} --backend=print-pir
            --emit-source ${sample})
if(NOT STEP_OUTPUT STREQUAL expected_pir)
    message(FATAL_ERROR "print-pir's output differs from paykan --emit-pir")
endif()

# 2. $PAYKAN_PLUGIN_PATH.
run_step("PAYKAN_PLUGIN_PATH paykan --backend=print-pir"
    ENV PAYKAN_PLUGIN_PATH=${build}
    COMMAND ${paykan} --backend=print-pir --emit-source ${sample})
if(NOT STEP_OUTPUT STREQUAL expected_pir)
    message(FATAL_ERROR "print-pir from PAYKAN_PLUGIN_PATH differs from --emit-pir")
endif()

# 3. Installed into the installation's plugin directory, its build tree
#    gone: the installed paykan finds it by itself.
run_step("install src/Backends/PrintPIR" COMMAND ${CMAKE_COMMAND} --install ${build})
file(REMOVE_RECURSE ${build})
run_step("installed paykan --backend=print-pir"
    COMMAND ${paykan} --backend=print-pir --emit-source ${sample})
if(NOT STEP_OUTPUT STREQUAL expected_pir)
    message(FATAL_ERROR "the installed print-pir differs from --emit-pir")
endif()
run_step("installed paykan --list-backends" COMMAND ${paykan} --list-backends)
string(FIND "${STEP_OUTPUT}" "\nprint-pir: prints the Paykan IR [${plugin_dir}/libpaykan_backend_print_pir." at)
if(at EQUAL -1)
    message(FATAL_ERROR "print-pir is not listed from the plugin directory:\n${STEP_OUTPUT}")
endif()
# --no-plugins leaves it out.
run_step("installed paykan --no-plugins --list-backends"
    COMMAND ${paykan} --no-plugins --list-backends)
if(STEP_OUTPUT MATCHES "print-pir")
    message(FATAL_ERROR "--no-plugins still lists print-pir:\n${STEP_OUTPUT}")
endif()

# -- ast-text (C frontend) ------------------------------------------------------
# Built, installed into the plugin directory, its build tree deleted; the
# installed paykan then runs a program given as `paykan --emit-ast` output,
# exactly like the source.
set(build ${WORK_DIR}/ast-text)
run_step("configure src/Frontends/ASTText"
    COMMAND ${CMAKE_COMMAND} -S ${PAYKAN_SOURCE_DIR}/src/Frontends/ASTText
            -B ${build} ${configure_args})
run_step("build src/Frontends/ASTText" COMMAND ${CMAKE_COMMAND} --build ${build})
run_step("install src/Frontends/ASTText" COMMAND ${CMAKE_COMMAND} --install ${build})
file(REMOVE_RECURSE ${build})
run_step("installed paykan --list-frontends" COMMAND ${paykan} --list-frontends)
string(FIND "${STEP_OUTPUT}" "ast-text: reads the AST interchange format [${plugin_dir}/libpaykan_frontend_ast_text." at)
if(at EQUAL -1)
    message(FATAL_ERROR "ast-text is not listed from the plugin directory:\n${STEP_OUTPUT}")
endif()
run_step("paykan --emit-ast" COMMAND ${paykan} --emit-ast ${sample})
file(WRITE ${WORK_DIR}/01_literals.pkn "${STEP_OUTPUT}")
run_step("paykan --frontend=ast-text --emit-pir"
    COMMAND ${paykan} --frontend=ast-text --emit-pir ${WORK_DIR}/01_literals.pkn)
if(NOT STEP_OUTPUT STREQUAL expected_pir)
    message(FATAL_ERROR "the program through ast-text differs from the source's")
endif()
run_step("paykan run" COMMAND ${paykan} run ${sample})
set(expected_run "${STEP_OUTPUT}")
run_step("paykan --frontend=ast-text run"
    COMMAND ${paykan} --frontend=ast-text run ${WORK_DIR}/01_literals.pkn)
if(NOT STEP_OUTPUT STREQUAL expected_run)
    message(FATAL_ERROR "running through ast-text differs:\n${STEP_OUTPUT}")
endif()
# A class's pure virtual methods have `_` for their bodies in the AST
# (docs/plugins/ast-format.md): the program runs through ast-text too.
set(pure ${PAYKAN_SOURCE_DIR}/samples/codegen/63_pure_virtual.pkn)
run_step("paykan --emit-ast (pure virtual)" COMMAND ${paykan} --emit-ast ${pure})
file(WRITE ${WORK_DIR}/63_pure_virtual.pkn "${STEP_OUTPUT}")
run_step("paykan run (pure virtual)" COMMAND ${paykan} run ${pure})
set(expected_run "${STEP_OUTPUT}")
run_step("paykan --frontend=ast-text run (pure virtual)"
    COMMAND ${paykan} --frontend=ast-text run ${WORK_DIR}/63_pure_virtual.pkn)
if(NOT STEP_OUTPUT STREQUAL expected_run)
    message(FATAL_ERROR "pure virtual methods through ast-text differ:\n${STEP_OUTPUT}")
endif()
# A negative number as a match pattern is one literal in the AST, `(int -1)`
# (docs/plugins/ast-format.md): ast-text reads back the AST the source has,
# and the program runs through it as from the source.
set(negative ${PAYKAN_SOURCE_DIR}/samples/codegen/72_negative_patterns.pkn)
run_step("paykan --emit-ast (negative patterns)" COMMAND ${paykan} --emit-ast ${negative})
set(expected_ast "${STEP_OUTPUT}")
file(WRITE ${WORK_DIR}/72_negative_patterns.ast "${STEP_OUTPUT}")
run_step("paykan --frontend=ast-text --emit-ast (negative patterns)"
    COMMAND ${paykan} --frontend=ast-text --emit-ast ${WORK_DIR}/72_negative_patterns.ast)
if(NOT STEP_OUTPUT STREQUAL expected_ast)
    message(FATAL_ERROR "negative patterns read back through ast-text differ:\n${STEP_OUTPUT}")
endif()
run_step("paykan run (negative patterns)" COMMAND ${paykan} run ${negative})
set(expected_run "${STEP_OUTPUT}")
run_step("paykan --frontend=ast-text run (negative patterns)"
    COMMAND ${paykan} --frontend=ast-text run ${WORK_DIR}/72_negative_patterns.ast)
if(NOT STEP_OUTPUT STREQUAL expected_run)
    message(FATAL_ERROR "negative patterns through ast-text differ:\n${STEP_OUTPUT}")
endif()
# Chains at the limit, 2048 links (docs/grammar.md section 9), run through
# ast-text as from the source: the AST is written, read back and compiled.
string(REPEAT " + 1" 2048 sum)
string(REPEAT ".toString()" 2048 calls)
file(WRITE ${WORK_DIR}/chain.pkn "import ::io;\nfn main() -> int {\n  x: int = 1${sum};\n  s = \"a\"${calls};\n  io::println(x.toString() + s);\n  return 0;\n}\n")
run_step("paykan run (chain)" COMMAND ${paykan} run ${WORK_DIR}/chain.pkn)
if(NOT STEP_OUTPUT STREQUAL "2049a\n")
    message(FATAL_ERROR "the chain at the limit printed:\n${STEP_OUTPUT}")
endif()
run_step("paykan --emit-ast (chain)" COMMAND ${paykan} --emit-ast ${WORK_DIR}/chain.pkn)
file(WRITE ${WORK_DIR}/chain.ast "${STEP_OUTPUT}")
run_step("paykan --frontend=ast-text run (chain)"
    COMMAND ${paykan} --frontend=ast-text run ${WORK_DIR}/chain.ast)
if(NOT STEP_OUTPUT STREQUAL "2049a\n")
    message(FATAL_ERROR "the chain at the limit through ast-text printed:\n${STEP_OUTPUT}")
endif()

# -- The advanced static path: a C++ backend in a driver of its own ----------
set(build ${WORK_DIR}/static-driver)
run_step("configure tests/OutOfTree/static-driver"
    COMMAND ${CMAKE_COMMAND} -S ${CMAKE_CURRENT_LIST_DIR}/static-driver
            -B ${build} ${configure_args})
run_step("build tests/OutOfTree/static-driver" COMMAND ${CMAKE_COMMAND} --build ${build})
run_step("paykan-static-echo --list-backends"
    COMMAND ${build}/paykan-static-echo --no-plugins --list-backends)
string(FIND "${STEP_OUTPUT}" "\nstatic-echo: linked in statically\n" at)
if(at EQUAL -1)
    message(FATAL_ERROR "static-echo is not linked in:\n${STEP_OUTPUT}")
endif()
# The driver is not installed beside a standard library: it is told where
# the installation's is, for the sample's `import ::io`.
file(GLOB stdlib_dir LIST_DIRECTORIES true "${prefix}/lib*/paykan/stdlib/*")
run_step("paykan-static-echo --emit-source"
    ENV PAYKAN_STDLIB=${stdlib_dir}
    COMMAND ${build}/paykan-static-echo --backend=static-echo --emit-source ${sample})
if(NOT STEP_OUTPUT STREQUAL expected_pir)
    message(FATAL_ERROR "static-echo's output differs from paykan --emit-pir")
endif()
# The custom driver loads plugins too: the installed print-pir is not in its
# plugin directory (it lives elsewhere), but --plugin works.
file(GLOB installed "${plugin_dir}/libpaykan_backend_print_pir.*")
run_step("paykan-static-echo --plugin --backend=print-pir"
    ENV PAYKAN_STDLIB=${stdlib_dir}
    COMMAND ${build}/paykan-static-echo --plugin=${installed}
            --backend=print-pir --emit-source ${sample})
if(NOT STEP_OUTPUT STREQUAL expected_pir)
    message(FATAL_ERROR "print-pir in the custom driver differs from --emit-pir")
endif()

file(REMOVE_RECURSE ${WORK_DIR})
message(STATUS "print-pir loads into the installed paykan and matches --emit-pir")
