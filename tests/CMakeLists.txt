set(TTKL_TT_METAL_ROOT
    "${PROJECT_SOURCE_DIR}/tt-metal"
    CACHE PATH "TT-Metal tree that the integration tests read")

# The LLVM directory may hold the cxxabi.h of libc++abi, which conflicts with
# libstdc++. Search it after the directories of the compiler.
set(CMAKE_INCLUDE_SYSTEM_FLAG_CXX "-idirafter ")

include(FetchContent)
set(INSTALL_GTEST OFF)
FetchContent_Declare(
  googletest
  URL https://github.com/google/googletest/releases/download/v1.17.0/googletest-1.17.0.tar.gz
  URL_HASH
    SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c
  SYSTEM FIND_PACKAGE_ARGS NAMES GTest)
FetchContent_MakeAvailable(googletest)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

function(ttkl_add_cpp_test name library)
  if(NOT TARGET ${library})
    message(STATUS "Test ${name} is disabled: no target ${library}")
    return()
  endif()
  add_executable(${name} ${ARGN})
  target_link_libraries(${name} PRIVATE ${library} GTest::gtest_main)
  add_test(NAME ${name} COMMAND ${name})
endfunction()

ttkl_add_cpp_test(
  tt_kernel_lint_tests
  tt_kernel_lint_analysis
  cpp/capture_test.cpp
  cpp/init_operation_pairing_test.cpp
  cpp/jit_capture_test.cpp
  cpp/translator_test.cpp
  cpp/wormhole_integration_test.cpp)
target_compile_definitions(
  tt_kernel_lint_tests PRIVATE TTKL_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
                               TTKL_TT_METAL_ROOT="${TTKL_TT_METAL_ROOT}")

ttkl_add_cpp_test(tt_kernel_lint_kernel_api_tests tt_kernel_lint_kernel_api
                  cpp/kernel_api_test.cpp)

ttkl_add_cpp_test(
  tt_kernel_lint_dataflow_tests tt_kernel_lint_dataflow
  cpp/analysis/mop_oracle_test.cpp cpp/analysis/origin_test.cpp
  cpp/analysis/solver_test.cpp cpp/analysis/transfer_function_test.cpp)

ttkl_add_cpp_test(tt_kernel_lint_api_lowering_tests tt_kernel_lint_api_lowering
                  cpp/analysis/kernel_api_lowering_test.cpp)

file(GLOB contract_tests CONFIGURE_DEPENDS cpp/contract/*_test.cpp)
file(GLOB contract_support CONFIGURE_DEPENDS cpp/contract/*.cpp)
set(contract_fuzz_main
    "${CMAKE_CURRENT_SOURCE_DIR}/cpp/contract/soundness_fuzz_main.cpp")
list(REMOVE_ITEM contract_support ${contract_tests} ${contract_fuzz_main})
ttkl_add_cpp_test(tt_kernel_lint_contract_tests tt_kernel_lint_contract
                  ${contract_tests} ${contract_support})
if(TARGET tt_kernel_lint_contract)
  add_executable(ttkl_contract_fuzz ${contract_fuzz_main} ${contract_support})
  target_link_libraries(ttkl_contract_fuzz PRIVATE tt_kernel_lint_contract)
  add_test(NAME contract_fuzz_smoke COMMAND ttkl_contract_fuzz --seeds=2000
                                            --jobs=4 --runs=128)
endif()

# Coverage-guided fuzzing needs instrumented libraries. Configure with Clang and
# CMAKE_CXX_FLAGS=-fsanitize=fuzzer-no-link,address,undefined.
if(TARGET tt_kernel_lint_contract AND CMAKE_CXX_FLAGS MATCHES "fuzzer-no-link")
  add_executable(ttkl_input_fuzz cpp/fuzz/input_fuzz.cpp)
  target_link_libraries(ttkl_input_fuzz PRIVATE tt_kernel_lint_contract)
  target_link_options(ttkl_input_fuzz PRIVATE -fsanitize=fuzzer)
endif()

foreach(name campaign check_sfpi fuzz jit_cli mutate parse_ast)
  add_test(NAME python_${name}
           COMMAND Python3::Interpreter -m unittest discover -s
                   "${CMAKE_CURRENT_SOURCE_DIR}" -p test_${name}.py)
endforeach()

function(ttkl_add_labelled_kernels backend target)
  if(NOT TARGET ${target})
    message(STATUS "Labelled kernels are disabled for ${backend}: no ${target}")
    return()
  endif()
  set(name labelled_kernels_${backend})
  add_test(
    NAME ${name}
    COMMAND
      Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/contract/run_cases.py"
      --backend ${backend} --executable $<TARGET_FILE:${target}> --metal
      "${TTKL_TT_METAL_ROOT}")
  set_tests_properties(${name} PROPERTIES SKIP_REGULAR_EXPRESSION
                                          "set TTKL_SFPI_ROOT")
endfunction()

ttkl_add_labelled_kernels(init-check tt-init-check)
ttkl_add_labelled_kernels(contract tt-contract-check)

function(ttkl_add_kernel_fuzzer name script)
  if(NOT TARGET tt-contract-check)
    return()
  endif()
  add_test(
    NAME ${name}
    COMMAND
      Python3::Interpreter
      "${CMAKE_CURRENT_SOURCE_DIR}/contract/fuzz/${script}" --executable
      $<TARGET_FILE:tt-contract-check> --metal "${TTKL_TT_METAL_ROOT}" --budget
      300 ${ARGN})
  set_tests_properties(
    ${name} PROPERTIES LABELS fuzz TIMEOUT 600 SKIP_REGULAR_EXPRESSION
                       "set TTKL_SFPI_ROOT")
endfunction()

ttkl_add_kernel_fuzzer(fuzz_kernels fuzz.py --seeds 1-8 --regressions)
ttkl_add_kernel_fuzzer(fuzz_relations relations.py --seeds 1-1)

add_executable(
  ttkl_measure
  "${PROJECT_SOURCE_DIR}/docs/research/unified-verification/prototypes/corpus/measure.cpp"
)
