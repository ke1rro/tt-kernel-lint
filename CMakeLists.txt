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
  tt_kernel_lint/src/ttkl/contract/dest_reach.cpp
  tt_kernel_lint/src/ttkl/contract/diagnostics.cpp
  tt_kernel_lint/src/ttkl/contract/hardware_effect.cpp
  tt_kernel_lint/src/ttkl/contract/hook.cpp
  tt_kernel_lint/src/ttkl/contract/hook_attachment.cpp
  tt_kernel_lint/src/ttkl/contract/kernel_lowering.cpp
  tt_kernel_lint/src/ttkl/contract/property_state.cpp
  tt_kernel_lint/src/ttkl/contract/register_map.cpp
  tt_kernel_lint/src/ttkl/contract/register_scope.cpp
  tt_kernel_lint/src/ttkl/contract/report.cpp
  tt_kernel_lint/src/ttkl/contract/report_builder.cpp
  tt_kernel_lint/src/ttkl/contract/sarif.cpp
  tt_kernel_lint/src/ttkl/contract/solver.cpp
  tt_kernel_lint/src/ttkl/contract/state_access.cpp
  tt_kernel_lint/src/ttkl/contract/thread_input.cpp
  tt_kernel_lint/src/ttkl/contract/unreported_write.cpp)
target_include_directories(tt_kernel_lint_contract
                           PRIVATE tt_kernel_lint/src/ttkl)
target_link_libraries(tt_kernel_lint_contract PUBLIC tt_kernel_lint_frontend
                                                     clangCodeGen)

add_library(
  tt_kernel_lint_cli STATIC tt_kernel_lint/src/ttkl/cli/config.cpp
                            tt_kernel_lint/src/ttkl/cli/live_capture.cpp)
target_include_directories(tt_kernel_lint_cli PRIVATE tt_kernel_lint/src/ttkl)
target_link_libraries(tt_kernel_lint_cli PUBLIC tt_kernel_lint_contract)

add_executable(ttkl-capture-shim
               tt_kernel_lint/tools/ttkl-capture-shim/main.cpp)

add_executable(tt-kernel-lint tt_kernel_lint/tools/tt-kernel-lint/inspect.cpp
                              tt_kernel_lint/tools/tt-kernel-lint/main.cpp)
target_link_libraries(tt-kernel-lint PRIVATE tt_kernel_lint_cli)
add_dependencies(tt-kernel-lint ttkl-capture-shim)

option(TTKL_BUILD_TESTS "Build the tt-kernel-lint GoogleTest suite" OFF)

if(TTKL_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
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
