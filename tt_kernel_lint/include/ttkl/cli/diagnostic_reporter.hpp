#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "llvm/Support/raw_ostream.h"

#include "ttkl/check/check.hpp"
#include "ttkl/check/check_registry.hpp"

namespace tt::lint {

/** Final severity level assigned to a reported diagnostic after applying `--warnings-as-errors`. */
enum class DiagnosticLevel : std::uint8_t {
    kWarning,
    kError,
};

/** Lowercase canonical name of `level` (`warning` or `error`). */
[[nodiscard]] constexpr std::string_view DiagnosticLevelName(DiagnosticLevel level) noexcept {
    switch (level) {
        case DiagnosticLevel::kWarning: return "warning";
        case DiagnosticLevel::kError: return "error";
    }
    return "unknown";
}

/** Deduplicated diagnostic enriched with its resolved severity level and contributing TRISC contexts. */
struct ReportedDiagnostic {
    Diagnostic diagnostic;
    DiagnosticLevel level{DiagnosticLevel::kWarning};
    // Sorted, deduplicated labels of every context that produced this diagnostic (e.g. "add_compute/0 math").
    std::vector<std::string> contexts;
};

/** Aggregate counts for one linter invocation. */
struct RunSummary {
    std::size_t contexts{0};
    std::size_t analyzed{0};
    std::size_t skipped_commands{0};
    std::size_t failed{0};
    std::size_t warnings{0};
    std::size_t errors{0};
};

/**
 * Collects diagnostics across compilation contexts, filters by minimum confidence, deduplicates identical findings
 * across `(variant, role)` contexts, and promotes matching checks from warning to error.
 */
class DiagnosticReporter {
    GlobList warnings_as_errors_;
    FindingConfidence min_confidence_;
    std::map<Diagnostic, std::set<std::string>> entries_;

public:
    DiagnosticReporter(GlobList warnings_as_errors, FindingConfidence min_confidence);

    /** Records a diagnostic produced while analyzing `context_label`. Drops findings below `min_confidence`. */
    void Add(Diagnostic diagnostic, std::string context_label);

    /**
     * Produces finalized diagnostics sorted deterministically by `(location, check_name, message, confidence, notes)`.
     */
    [[nodiscard]] std::vector<ReportedDiagnostic> Finalize() const;
};

/** Renders diagnostics in Clang-compatible text format (using ANSI colors only when `out.has_colors()`). */
void RenderText(std::span<const ReportedDiagnostic> diagnostics, llvm::raw_ostream& out);

/** Renders diagnostics and run summary as a versioned JSON document (`{"version": 1, ...}`). */
void RenderJson(std::span<const ReportedDiagnostic> diagnostics, const RunSummary& summary, llvm::raw_ostream& out);

/** Renders diagnostics as a SARIF v2.1.0 log suitable for GitHub Code Scanning and IDE SARIF viewers. */
void RenderSarif(
    std::span<const ReportedDiagnostic> diagnostics, std::span<const CheckInfo> rules, llvm::raw_ostream& out);

}  // namespace tt::lint
