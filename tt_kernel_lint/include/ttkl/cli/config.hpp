#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/check/check.hpp"
#include "ttkl/compilation_ctx.hpp"

namespace llvm::vfs {
class FileSystem;
}  // namespace llvm::vfs

namespace tt::lint {

inline constexpr llvm::StringRef kConfigFilename{".tt-kernel-lint.yaml"};
inline constexpr llvm::StringRef kInputLogEnvVar{"TTKL_INPUT_LOG"};

/** Diagnostic output format supported by the CLI. */
enum class OutputFormat : std::uint8_t {
    kText,
    kJson,
    kSarif,
};

/** Lowercase canonical name of `format` (`text`, `json`, or `sarif`). */
[[nodiscard]] constexpr std::string_view OutputFormatName(OutputFormat format) noexcept {
    switch (format) {
        case OutputFormat::kText: return "text";
        case OutputFormat::kJson: return "json";
        case OutputFormat::kSarif: return "sarif";
    }
    return "unknown";
}

/** Parses `text`, `json`, or `sarif`; returns std::nullopt for any other input. */
[[nodiscard]] constexpr std::optional<OutputFormat> ParseOutputFormat(std::string_view name) noexcept {
    if (name == "text") {
        return OutputFormat::kText;
    }
    if (name == "json") {
        return OutputFormat::kJson;
    }
    if (name == "sarif") {
        return OutputFormat::kSarif;
    }
    return std::nullopt;
}

/** Usage or configuration error that maps to CLI exit code 2. */
class UsageError final : public llvm::ErrorInfo<UsageError> {
    std::string message_;

public:
    static char ID;

    explicit UsageError(std::string message) : message_(std::move(message)) {}

    void log(llvm::raw_ostream& os) const override;
    [[nodiscard]] std::error_code convertToErrorCode() const override;
};

/** Effective, validated configuration for one `tt-kernel-lint` run. */
struct LintConfig {
    // Input & capture selection (CLI / environment only; never loaded from YAML).
    std::string jit_log;
    std::string compile_commands;
    std::vector<std::string> source_files;
    std::string kernel;
    std::optional<ThreadRole> role;

    // Checks & severity (YAML-able).
    std::string checks{"*"};
    std::string warnings_as_errors;
    FindingConfidence min_confidence{FindingConfidence::kPossible};

    // Output & execution (YAML-able).
    OutputFormat format{OutputFormat::kText};
    bool quiet{false};
    bool show_clang_warnings{false};
    std::uint32_t jobs{1};

    // Developer debug options (CLI only).
    bool print_translation{false};
    std::string ast_dump_filter;

    // Path of the loaded configuration file, if any.
    std::optional<std::string> config_file;
};

/** Partial overlay of YAML-configurable fields; nullopt means "not specified at this layer". */
struct ConfigLayer {
    std::optional<std::string> checks;
    std::optional<std::string> warnings_as_errors;
    std::optional<FindingConfidence> min_confidence;
    std::optional<OutputFormat> format;
    std::optional<bool> quiet;
    std::optional<bool> show_clang_warnings;
    std::optional<std::uint32_t> jobs;
};

/** Raw CLI arguments captured from llvm::cl (decoupled from globals for unit testing). */
struct CliOptions {
    // Explicit CLI overrides for YAML-able fields (present only when the flag was given on the command line).
    std::optional<std::string> checks;
    std::optional<std::string> warnings_as_errors;
    std::optional<std::string> min_confidence;
    std::optional<std::string> format;
    std::optional<bool> quiet;
    std::optional<bool> show_clang_warnings;
    std::optional<std::uint32_t> jobs;

    // CLI-only flags.
    std::string jit_log;
    std::string compile_commands;
    std::vector<std::string> source_files;
    std::string kernel;
    std::string role;
    std::string config_file;
    bool no_config{false};
    bool print_translation{false};
    std::string ast_dump_filter;

    // Set to false for query commands (--list-checks, --dump-config) that do not require an input source.
    bool require_input{true};
};

/** Parses a `.tt-kernel-lint.yaml` document into a partial ConfigLayer. Returns UsageError on invalid YAML. */
[[nodiscard]] llvm::Expected<ConfigLayer> ParseConfigYaml(llvm::StringRef text, llvm::StringRef source_name);

/** Walks upward from `start_directory` looking for `.tt-kernel-lint.yaml` in `fs`. */
[[nodiscard]] std::optional<std::string> FindConfigFile(llvm::StringRef start_directory, llvm::vfs::FileSystem& fs);

/**
 * Resolves the effective configuration following strict precedence:
 *   defaults < .tt-kernel-lint.yaml < environment (TTKL_INPUT_LOG) < explicit CLI flags.
 *
 * Returns a UsageError (exit code 2) for invalid flag combinations, unknown enum values, malformed globs, or
 * unreadable/malformed configuration files.
 */
[[nodiscard]] llvm::Expected<LintConfig> ResolveConfig(
    const CliOptions& cli,
    llvm::function_ref<std::optional<std::string>(llvm::StringRef)> getenv,
    llvm::vfs::FileSystem& fs,
    llvm::StringRef working_directory);

/** Serializes the YAML-configurable fields of `config` in `.tt-kernel-lint.yaml` format. */
void DumpConfig(const LintConfig& config, llvm::raw_ostream& out);

}  // namespace tt::lint
