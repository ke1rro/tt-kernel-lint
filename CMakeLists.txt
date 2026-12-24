cmake_minimum_required(VERSION 4.0)

project(tt-kernel-lint LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

find_package(LLVM REQUIRED CONFIG)
find_package(Clang REQUIRED CONFIG)

# The Clang libraries may refer to the shared LLVM library. A second, static
# copy of LLVM in the same program breaks comparisons by address, for example
# those of floating-point formats.
if(LLVM_LINK_LLVM_DYLIB)
  set(TTKL_LLVM_LIBRARIES LLVM)
else()
  llvm_map_components_to_libnames(
    TTKL_LLVM_LIBRARIES
    analysis
    core
    demangle
    ipo
    passes
    scalaropts
    support
    transformutils)
endif()

add_library(
  tt_kernel_lint_frontend STATIC
  tt_kernel_lint/src/ttkl/capture.cpp
  tt_kernel_lint/src/ttkl/frontend.cpp
  tt_kernel_lint/src/ttkl/jit_capture.cpp
  tt_kernel_lint/src/ttkl/sfpi_toolchain.cpp
  tt_kernel_lint/src/ttkl/translator.cpp
  tt_kernel_lint/src/ttkl/sfpi_profiles.cpp)
target_include_directories(tt_kernel_lint_frontend
                           PUBLIC tt_kernel_lint/include)
target_include_directories(tt_kernel_lint_frontend SYSTEM
                           PUBLIC ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
target_link_libraries(
  tt_kernel_lint_frontend
  PUBLIC clangTooling
         clangFrontend
         clangDriver
         clangSerialization
         clangAST
         clangBasic
         ${TTKL_LLVM_LIBRARIES})

if(NOT LLVM_ENABLE_RTTI)
  target_compile_options(tt_kernel_lint_frontend PUBLIC -fno-rtti)
endif()

add_library(tt_kernel_lint_kernel_api INTERFACE)
target_include_directories(tt_kernel_lint_kernel_api
                           INTERFACE tt_kernel_lint/include)

add_library(
  tt_kernel_lint_dataflow STATIC
  tt_kernel_lint/src/ttkl/analysis/fact_space.cpp
  tt_kernel_lint/src/ttkl/analysis/program.cpp
  tt_kernel_lint/src/ttkl/analysis/solver.cpp
  tt_kernel_lint/src/ttkl/analysis/transfer_function.cpp)
target_include_directories(tt_kernel_lint_dataflow
                           PUBLIC tt_kernel_lint/include)
target_include_directories(tt_kernel_lint_dataflow
                           PRIVATE tt_kernel_lint/src/ttkl)
target_include_directories(tt_kernel_lint_dataflow SYSTEM
                           PUBLIC ${LLVM_INCLUDE_DIRS})
target_link_libraries(tt_kernel_lint_dataflow PUBLIC ${TTKL_LLVM_LIBRARIES})

if(NOT LLVM_ENABLE_RTTI)
  target_compile_options(tt_kernel_lint_dataflow PUBLIC -fno-rtti)
endif()

add_library(
  tt_kernel_lint_api_lowering STATIC
  tt_kernel_lint/src/ttkl/analysis/kernel_api_lowering.cpp
  tt_kernel_lint/src/ttkl/analysis/lowering_manager.cpp)
target_include_directories(tt_kernel_lint_api_lowering
                           PRIVATE tt_kernel_lint/src/ttkl)
target_link_libraries(tt_kernel_lint_api_lowering
                      PUBLIC tt_kernel_lint_dataflow tt_kernel_lint_kernel_api)

add_executable(tt-kernel-lint tt_kernel_lint/src/main.cpp)
target_link_libraries(tt-kernel-lint PRIVATE tt_kernel_lint_frontend)

add_library(tt_kernel_lint_analysis STATIC
            tt_kernel_lint/src/ttkl/check/checker.cpp)
target_link_libraries(
  tt_kernel_lint_analysis PUBLIC tt_kernel_lint_api_lowering
                                 tt_kernel_lint_frontend clangAnalysis)
target_include_directories(tt_kernel_lint_analysis
                           PRIVATE tt_kernel_lint/src/ttkl)

add_executable(tt-init-check tt_kernel_lint/tools/tt-init-check/main.cpp)
target_link_libraries(tt-init-check PRIVATE tt_kernel_lint_analysis)
target_compile_options(
  tt-init-check
  PRIVATE $<$<AND:$<CONFIG:Debug>,$<CXX_COMPILER_ID:Clang>>:-fstandalone-debug>)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(EmbedFiles)
ttkl_embed_files(
  "${CMAKE_CURRENT_BINARY_DIR}/embedded_files.cpp"
  tt::lint::contract
  contract/embedded_files.hpp
  kContractsYaml
  "${CMAKE_CURRENT_SOURCE_DIR}/specs/contracts/llk_contracts.yaml"
  kSanitizerApiHeader
  "${CMAKE_CURRENT_SOURCE_DIR}/tt_kernel_lint/device/sanitizer_api.h"
  kLlkAssertHeader
  "${CMAKE_CURRENT_SOURCE_DIR}/tt_kernel_lint/device/llk_assert.h")

add_library(
  tt_kernel_lint_contract STATIC
  "${CMAKE_CURRENT_BINARY_DIR}/embedded_files.cpp"
  tt_kernel_lint/src/ttkl/contract/checker.cpp
  tt_kernel_lint/src/ttkl/contract/contract_library.cpp
  tt_kernel_lint/src/ttkl/contract/hardware_effect.cpp
  tt_kernel_lint/src/ttkl/contract/hook.cpp
  tt_kernel_lint/src/ttkl/contract/hook_attachment.cpp
  tt_kernel_lint/src/ttkl/contract/kernel_lowering.cpp
  tt_kernel_lint/src/ttkl/contract/property_state.cpp
  tt_kernel_lint/src/ttkl/contract/register_map.cpp
  tt_kernel_lint/src/ttkl/contract/register_scope.cpp
  tt_kernel_lint/src/ttkl/contract/report.cpp
  tt_kernel_lint/src/ttkl/contract/report_builder.cpp
  tt_kernel_lint/src/ttkl/contract/solver.cpp
  tt_kernel_lint/src/ttkl/contract/state_access.cpp
  tt_kernel_lint/src/ttkl/contract/unreported_write.cpp)
target_include_directories(tt_kernel_lint_contract
                           PRIVATE tt_kernel_lint/src/ttkl)
target_link_libraries(tt_kernel_lint_contract PUBLIC tt_kernel_lint_frontend
                                                     clangCodeGen)

add_executable(tt-contract-check
               tt_kernel_lint/tools/tt-contract-check/main.cpp)
target_link_libraries(tt-contract-check PRIVATE tt_kernel_lint_contract)

option(TTKL_BUILD_TESTS "Build the tt-kernel-lint GoogleTest suite" OFF)

if(TTKL_BUILD_TESTS)
  enable_testing()
  find_package(GTest REQUIRED)
  add_executable(
    tt_kernel_lint_tests
    tests/cpp/capture_test.cpp tests/cpp/init_operation_pairing_test.cpp
    tests/cpp/jit_capture_test.cpp tests/cpp/translator_test.cpp
    tests/cpp/wormhole_integration_test.cpp)
  target_link_libraries(tt_kernel_lint_tests PRIVATE tt_kernel_lint_analysis
                                                     GTest::gtest_main)
  target_compile_definitions(
    tt_kernel_lint_tests PRIVATE TTKL_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
  add_test(NAME tt_kernel_lint_tests COMMAND tt_kernel_lint_tests)

  add_executable(tt_kernel_lint_kernel_api_tests tests/cpp/kernel_api_test.cpp)
  target_link_libraries(tt_kernel_lint_kernel_api_tests
                        PRIVATE tt_kernel_lint_kernel_api GTest::gtest_main)
  add_test(NAME tt_kernel_lint_kernel_api_tests
           COMMAND tt_kernel_lint_kernel_api_tests)

  add_executable(
    tt_kernel_lint_dataflow_tests
    tests/cpp/analysis/mop_oracle_test.cpp tests/cpp/analysis/origin_test.cpp
    tests/cpp/analysis/solver_test.cpp
    tests/cpp/analysis/transfer_function_test.cpp)
  target_link_libraries(tt_kernel_lint_dataflow_tests
                        PRIVATE tt_kernel_lint_dataflow GTest::gtest_main)
  add_test(NAME tt_kernel_lint_dataflow_tests
           COMMAND tt_kernel_lint_dataflow_tests)

  add_executable(tt_kernel_lint_api_lowering_tests
                 tests/cpp/analysis/kernel_api_lowering_test.cpp)
  target_link_libraries(tt_kernel_lint_api_lowering_tests
                        PRIVATE tt_kernel_lint_api_lowering GTest::gtest_main)
  add_test(NAME tt_kernel_lint_api_lowering_tests
           COMMAND tt_kernel_lint_api_lowering_tests)
endif()

option(BUILD_KERNELS
       "Build the Metalium host example and its runtime dependencies" OFF)

if(BUILD_KERNELS)
  set(WITH_PYTHON_BINDINGS OFF)
  set(ENABLE_DISTRIBUTED OFF)
  add_subdirectory(tt-metal EXCLUDE_FROM_ALL)
  add_executable(example_kernel example_kernel/main.cpp)
  target_link_libraries(example_kernel PRIVATE TT::Metalium)
  target_compile_definitions(
    example_kernel
    PRIVATE
      EXAMPLE_KERNEL_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/example_kernel")
endif()
