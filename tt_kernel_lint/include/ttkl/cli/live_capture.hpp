#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/compilation_ctx.hpp"

namespace tt::lint {

inline constexpr llvm::StringRef kDefaultCaptureDir{".ttkl-capture"};
inline constexpr llvm::StringRef kCaptureDirEnvVar{"TTKL_CAPTURE_DIR"};
inline constexpr llvm::StringRef kCaptureShimName{"ttkl-capture-shim"};

/** Mechanism that supplied the captured compilation commands. */
enum class CaptureMethod : std::uint8_t {
    kArgvShim,
    kJitLogFallback,
};

/** Lowercase canonical name of `method` (`argv-shim` or `jit-log-fallback`). */
[[nodiscard]] constexpr std::string_view CaptureMethodName(CaptureMethod method) noexcept {
    switch (method) {
        case CaptureMethod::kArgvShim: return "argv-shim";
        case CaptureMethod::kJitLogFallback: return "jit-log-fallback";
    }
    return "unknown";
}

/** Configuration for a live JIT capture session. */
struct LiveCaptureOptions {
    std::string output_dir;
    std::vector<std::string> command;
    // Path to `ttkl-capture-shim`; auto-discovered beside the executable when empty.
    std::string shim_executable;
    // Continue verification and return captured data even if the child process exits non-zero.
    bool keep_going{false};
    // Stream child stdout/stderr to `child_output` live while also recording `jit.log`.
    bool tee_to_terminal{true};
    // Validate SFPI toolchain discovery and command translation during VerifyCapture().
    bool verify_translation{true};
};

/** Completeness check result for one captured compute-kernel context. */
struct ContextVerification {
    KernelId kernel;
    std::string directory;
    std::string source_file;
    std::string kernel_source;
    std::vector<std::string> missing_files;
    std::string translation_error;

    [[nodiscard]] bool ok() const noexcept { return missing_files.empty() && translation_error.empty(); }
};

/** Aggregate completeness check over an entire capture directory. */
struct CaptureVerification {
    std::vector<ContextVerification> contexts;
    std::vector<std::string> errors;
    std::vector<std::string> warnings;
    std::size_t skipped_commands{0};

    [[nodiscard]] bool ok() const noexcept;
};

/** Artifacts and verification summary produced by RunLiveCapture(). */
struct LiveCaptureResult {
    std::string capture_dir;
    std::string cache_dir;
    std::string jit_log_path;
    std::string compile_commands_path;
    std::string manifest_path;
    int child_exit_code{0};
    CaptureMethod method{CaptureMethod::kArgvShim};
    CaptureVerification verification;
};

/** Locates `ttkl-capture-shim` next to the current binary (derived from `argv0`) or on PATH. */
[[nodiscard]] std::optional<std::string> FindCaptureShim(llvm::StringRef argv0);

/**
 * Verifies that a captured compilation database preserves the full analysis context on disk:
 * working directories, source translation units, forced `-include` headers, generated TT-Metal headers
 * (`defines_generated.h`, `chlkc_descriptors.h`, `chlkc_<role>.cpp`, plus any generated headers and kernel source
 * `#include`d by `chlkc_<role>.cpp`), capture-local include directories, role completeness per `(kernel, variant)`,
 * and optionally SFPI command translation.
 */
[[nodiscard]] CaptureVerification VerifyCapture(
    llvm::StringRef capture_dir,
    llvm::StringRef compile_commands_path,
    llvm::StringRef jit_log_path = {},
    bool verify_translation = true);

/**
 * Runs `options.command` under an isolated TT-Metal JIT capture environment:
 *   - replaces `<output_dir>/cache` of an earlier capture, and fails if another program made that directory;
 *   - redirects `TT_METAL_CACHE` into `<output_dir>/cache` to preserve generated headers and PCH;
 *   - forces JIT compilation and compile-command logging while teeing output to `<output_dir>/jit.log`;
 *   - intercepts verbatim compiler `argv` via `ttkl-capture-shim` (`TT_METAL_CCACHE_KERNEL_SUPPORT=1`) with automatic
 *     fallback to `jit.log` if the child unsets it;
 *   - writes deduplicated `<output_dir>/compile_commands.json` and `<output_dir>/manifest.json` and runs
 *     VerifyCapture().
 */
[[nodiscard]] llvm::Expected<LiveCaptureResult> RunLiveCapture(
    const LiveCaptureOptions& options, llvm::raw_ostream& child_output, llvm::raw_ostream& status_err);

}  // namespace tt::lint
