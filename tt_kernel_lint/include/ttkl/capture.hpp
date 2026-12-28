#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include "ttkl/compilation_ctx.hpp"

namespace tt::lint {

/** Supported compilation input formats. */
enum class CaptureFormat : std::uint8_t {
    kJitLog,
    kCompileCommands,
};

/** Optional selection applied while loading compilation contexts. */
struct CaptureFilter {
    // <name> or <name>/<variant>; empty selects every kernel.
    std::string kernel;
    std::optional<ThreadRole> role;
};

/** Result of loading a JIT capture log or JSON compilation database. */
struct CaptureResult {
    // Compute-kernel contexts passing the capture filter.
    std::vector<Context> contexts;
    // Non-compute commands skipped (firmware, data-movement kernels).
    std::size_t skipped{0};
    // Per-command identification errors encountered while scanning the capture.
    std::vector<std::string> errors;
};

/** Whether `kernel` passes `filter`. A trailing '/' in the requested name is ignored, as in FULL_KERNEL_NAME. */
[[nodiscard]] bool MatchesCaptureFilter(const KernelId& kernel, const CaptureFilter& filter);

/**
 * Reads compile commands from a JSON compilation database.
 *
 * `path` may be either a directory containing `compile_commands.json` (matching `clang-tidy -p <dir>`) or a direct
 * path to a JSON file.
 */
[[nodiscard]] llvm::Expected<std::vector<CompileCommand>> ReadCompileCommands(llvm::StringRef path);

/**
 * Loads compute-kernel compilation contexts from a JIT log or JSON compilation database.
 *
 * Only compute-kernel commands with COMPILE_FOR_TRISC are returned; firmware and data-movement commands are counted in
 * `CaptureResult::skipped`. Fails only if the input itself cannot be read or parsed; per-command identification errors
 * are recorded in `CaptureResult::errors` so valid contexts in the same capture are still returned.
 */
[[nodiscard]] llvm::Expected<CaptureResult> LoadCapture(
    CaptureFormat format, llvm::StringRef path, const CaptureFilter& filter);

/**
 * Reads TT-Metal JIT compiler commands from a log produced with
 * TT_METAL_LOG_KERNELS_COMPILE_COMMANDS=1.
 *
 * Only compute-kernel commands with COMPILE_FOR_TRISC are returned. Firmware
 * and data-movement commands are skipped.
 *
 * @return An error if the log cannot be read, a compile command line is malformed, or a compute kernel command has
 * missing or inconsistent role and name defines.
 */
[[nodiscard]] llvm::Expected<std::vector<Context>> ReadCaptureLog(llvm::StringRef path, const CaptureFilter& filter);

/**
 * Information extracted from a TT-Metal generated TRISC wrapper (`chlkc_{unpack,math,pack}.cpp`).
 */
struct TriscWrapperInfo {
    std::string wrapper_path;
    std::vector<std::string> prolog_includes;
    std::string kernel_source;
};

/**
 * Inspects the TT-Metal generated TRISC wrapper (`../chlkc_<role>.cpp`) for `context`, if present on disk.
 *
 * Returns std::nullopt when `context` does not use a TT-Metal `trisc*` layout or the wrapper file cannot be read.
 */
[[nodiscard]] std::optional<TriscWrapperInfo> InspectTriscWrapper(const Context& context);

/**
 * Whether `file` matches at least one path filter in `filters` (returns true when `filters` is empty).
 *
 * `file` is resolved lexically against `base_directory` and each filter against `working_directory` without touching
 * the filesystem. A relative filter also matches any trailing path-component suffix of `file` (e.g. `compute/add.cpp`
 * matches `/repo/kernels/compute/add.cpp`, whereas `add.cpp` does not match `/repo/kernels/bad_add.cpp`).
 */
[[nodiscard]] bool MatchesSourceFilter(
    llvm::StringRef file,
    llvm::StringRef base_directory,
    std::span<const std::string> filters,
    llvm::StringRef working_directory = {});

}  // namespace tt::lint
