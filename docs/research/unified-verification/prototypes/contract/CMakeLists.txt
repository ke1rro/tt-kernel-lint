cmake_minimum_required(VERSION 3.22)
project(unified-verification-prototype LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(TTKL_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.."
    CACHE PATH "tt-kernel-lint checkout")
set(TTKL_BUILD
    "${TTKL_ROOT}/build"
    CACHE PATH "tt-kernel-lint build directory")

find_package(LLVM 20.1 REQUIRED CONFIG)
find_package(Clang REQUIRED CONFIG)
add_library(ttkl_frontend STATIC IMPORTED)
set_target_properties(
  ttkl_frontend PROPERTIES IMPORTED_LOCATION
                           "${TTKL_BUILD}/libtt_kernel_lint_frontend.a")

add_executable(
  uvc
  static/main.cpp
  static/lowering.cpp
  static/events.cpp
  static/domain.cpp
  static/solver.cpp
  static/profiles.cpp
  static/footprint.cpp)
target_include_directories(uvc PRIVATE "${TTKL_ROOT}/tt_kernel_lint/include"
                                       include)
target_include_directories(uvc SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS}
                                              ${CLANG_INCLUDE_DIRS})
target_link_libraries(
  uvc
  PRIVATE ttkl_frontend
          clangTooling
          clangCodeGen
          clangFrontend
          clangDriver
          clangSerialization
          clangAST
          clangBasic
          LLVM)
if(NOT LLVM_ENABLE_RTTI)
  target_compile_options(uvc PRIVATE -fno-rtti)
endif()
