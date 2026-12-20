#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "llvm/Support/Error.h"

#include "ttkl/compilation_ctx.hpp"
#include "ttkl/source_position.hpp"

namespace clang {
class ASTContext;
}  // namespace clang

namespace tt::lint {

/** Analysis confidence of a reported finding. */
enum class FindingConfidence : std::uint8_t {
    kPossible,
    kDefinite,
};

/** Lowercase canonical name of `confidence` (used in CLI flags, YAML, JSON, and SARIF). */
[[nodiscard]] constexpr std::string_view FindingConfidenceName(FindingConfidence confidence) noexcept {
    switch (confidence) {
        case FindingConfidence::kPossible: return "possible";
        case FindingConfidence::kDefinite: return "definite";
    }
    return "unknown";
}

/** Parses `possible` or `definite`; returns std::nullopt for any other input. */
[[nodiscard]] constexpr std::optional<FindingConfidence> ParseFindingConfidence(std::string_view name) noexcept {
    if (name == "possible") {
        return FindingConfidence::kPossible;
    }
    if (name == "definite") {
        return FindingConfidence::kDefinite;
    }
    return std::nullopt;
}

/** Auxiliary note attached to a diagnostic (e.g., state origin, cleanup hint, or SDK site). */
struct DiagnosticNote {
    // Empty for context-level notes that are not tied to a single source location.
    std::optional<SourcePosition> location;
    std::string message;

    [[nodiscard]] auto operator<=>(const DiagnosticNote&) const = default;
};

/**
 * Single finding emitted by a LintCheck, decoupled from checker internals and output formatting.
 *
 * Severity level (warning vs error) is intentionally omitted here and assigned later by the diagnostic reporter
 * according to `--warnings-as-errors`.
 */
struct Diagnostic {
    std::string check_name;
    SourcePosition location;
    std::string message;
    FindingConfidence confidence{FindingConfidence::kDefinite};
    std::vector<DiagnosticNote> notes;

    [[nodiscard]] auto operator<=>(const Diagnostic&) const = default;
};

/** Metadata describing one logical check exposed to `--checks` and `--list-checks`. */
struct CheckInfo {
    std::string_view name;
    std::string_view description;
};

/** Per-compilation context passed into LintCheck::Run(). */
struct CheckContext {
    const Context& compilation;
};

/**
 * Provider of one or more named lint checks that inspect a parsed TRISC AST.
 *
 * A single provider may produce diagnostics under several check names (for example, one dataflow pass classifying
 * findings into `tt-exu-state`, `tt-dst-lifecycle`, `tt-dest-acc`, and `tt-kernel-exit`), avoiding redundant analysis
 * passes while preserving per-check filtering and severity control.
 */
class LintCheck {
public:
    virtual ~LintCheck() = default;

    LintCheck(const LintCheck&) = delete;
    LintCheck(LintCheck&&) = delete;
    LintCheck& operator=(const LintCheck&) = delete;
    LintCheck& operator=(LintCheck&&) = delete;

    /** Logical checks produced by this provider. Must remain valid for the lifetime of the provider. */
    [[nodiscard]] virtual std::span<const CheckInfo> Checks() const noexcept = 0;

    /** Runs the analysis on `ast` and appends any emitted diagnostics to `diagnostics`. */
    [[nodiscard]] virtual llvm::Error Run(
        clang::ASTContext& ast, const CheckContext& context, std::vector<Diagnostic>& diagnostics) const = 0;

protected:
    LintCheck() = default;
};

}  // namespace tt::lint
