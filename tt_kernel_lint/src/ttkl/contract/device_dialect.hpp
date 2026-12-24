#pragma once

#include <array>
#include <string_view>

namespace tt::lint::contract {

/**
 * Options that give a C++20 parse the language macros of SFPI GCC 15.1 in C++17 mode.
 *
 * The device build selects its preprocessor branches with these values. Generated from the difference between
 * `riscv-tt-elf-g++ -std=c++17 -dM -E` and `clang++-20 -std=c++20 -dM -E`.
 */
inline constexpr auto kDeviceDialectOptions{std::to_array<std::string_view>({
    "-Wno-builtin-macro-redefined",
    "-D__cplusplus=201703L",
    "-U__cpp_aggregate_paren_init",
    "-U__cpp_char8_t",
    "-U__cpp_concepts",
    "-U__cpp_conditional_explicit",
    "-U__cpp_consteval",
    "-D__cpp_constexpr=201603L",
    "-U__cpp_constexpr_dynamic_alloc",
    "-U__cpp_constexpr_in_decltype",
    "-U__cpp_constinit",
    "-U__cpp_deleted_function",
    "-U__cpp_designated_initializers",
    "-D__cpp_generic_lambdas=201304L",
    "-U__cpp_impl_coroutine",
    "-U__cpp_impl_destroying_delete",
    "-U__cpp_impl_three_way_comparison",
    "-D__cpp_init_captures=201304L",
    "-U__cpp_named_character_escapes",
    "-U__cpp_pack_indexing",
    "-U__cpp_placeholder_variables",
    "-D__cpp_runtime_arrays=198712L",
    "-D__cpp_rvalue_reference=200610L",
    "-D__cpp_static_assert=201411L",
    "-U__cpp_static_call_operator",
    "-D__cpp_structured_bindings=201606L",
    "-D__cpp_unicode_characters=201411L",
    "-U__cpp_using_enum",
    "-U__cpp_variadic_friend",
})};

}  // namespace tt::lint::contract
