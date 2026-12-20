cmake_minimum_required(VERSION 4.0)

project(tt-kernel-lint LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

find_package(LLVM REQUIRED CONFIG)
find_package(Clang REQUIRED CONFIG)

add_library(
  tt_kernel_lint_frontend STATIC
  tt_kernel_lint/src/ttkl/capture.cpp
  tt_kernel_lint/src/ttkl/frontend.cpp
  tt_kernel_lint/src/ttkl/jit_capture.cpp
  tt_kernel_lint/src/ttkl/sfpi_toolchain.cpp
  tt_kernel_lint/src/ttkl/translator.cpp
  tt_kernel_lint/src/ttkl/wormhole_profile.cpp)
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
         LLVMSupport)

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
target_link_libraries(tt_kernel_lint_dataflow PUBLIC LLVMSupport)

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

add_library(tt_kernel_lint_analysis STATIC
            tt_kernel_lint/src/ttkl/check/checker.cpp)
target_link_libraries(
  tt_kernel_lint_analysis PUBLIC tt_kernel_lint_api_lowering
                                 tt_kernel_lint_frontend clangAnalysis)
target_include_directories(tt_kernel_lint_analysis
                           PRIVATE tt_kernel_lint/src/ttkl)

add_library(
  tt_kernel_lint_checks STATIC tt_kernel_lint/src/ttkl/check/check_registry.cpp
                               tt_kernel_lint/src/ttkl/check/dataflow_check.cpp)
target_include_directories(tt_kernel_lint_checks
                           PRIVATE tt_kernel_lint/src/ttkl)
target_link_libraries(tt_kernel_lint_checks PUBLIC tt_kernel_lint_analysis
                                                   tt_kernel_lint_frontend)

add_library(
  tt_kernel_lint_cli STATIC
  tt_kernel_lint/src/ttkl/cli/config.cpp
  tt_kernel_lint/src/ttkl/cli/diagnostic_reporter.cpp
  tt_kernel_lint/src/ttkl/cli/live_capture.cpp
  tt_kernel_lint/src/ttkl/cli/runner.cpp)
target_include_directories(tt_kernel_lint_cli PRIVATE tt_kernel_lint/src/ttkl)
target_link_libraries(tt_kernel_lint_cli PUBLIC tt_kernel_lint_checks
                                                tt_kernel_lint_frontend)

add_executable(ttkl tt_kernel_lint/src/main.cpp)
target_link_libraries(ttkl PRIVATE tt_kernel_lint_cli)
add_dependencies(ttkl ttkl-capture-shim)

add_executable(ttkl-capture-shim
               tt_kernel_lint/tools/ttkl-capture-shim/main.cpp)

add_executable(tt-init-check tt_kernel_lint/tools/tt-init-check/main.cpp)
target_link_libraries(tt-init-check PRIVATE tt_kernel_lint_cli)
target_compile_options(
  tt-init-check
  PRIVATE $<$<AND:$<CONFIG:Debug>,$<CXX_COMPILER_ID:Clang>>:-fstandalone-debug>)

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

  add_executable(
    tt_kernel_lint_cli_tests
    tests/cpp/capture_shim_test.cpp
    tests/cpp/check_registry_test.cpp
    tests/cpp/config_test.cpp
    tests/cpp/dataflow_check_test.cpp
    tests/cpp/diagnostic_reporter_test.cpp
    tests/cpp/live_capture_test.cpp
    tests/cpp/runner_test.cpp)
  target_link_libraries(tt_kernel_lint_cli_tests PRIVATE tt_kernel_lint_cli
                                                         GTest::gtest_main)
  target_compile_definitions(
    tt_kernel_lint_cli_tests
    PRIVATE TTKL_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
            TTKL_CAPTURE_SHIM_PATH="$<TARGET_FILE:ttkl-capture-shim>"
            TTKL_BIN_PATH="$<TARGET_FILE:ttkl>")
  add_dependencies(tt_kernel_lint_cli_tests ttkl ttkl-capture-shim)
  add_test(NAME tt_kernel_lint_cli_tests COMMAND tt_kernel_lint_cli_tests)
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
