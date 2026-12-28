#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/GlobPattern.h"

namespace tt::lint::contract {

/** How urgent a finding is for the author of a kernel. It does not change the verdict of the analysis. */
enum class Severity : std::uint8_t {
    /** Something that the analysis cannot decide or does not cover. */
    kRemark,
    /** A rule is broken, but nothing shows that the kernel computes something else because of it. */
    kWarning,
    /** A rule is broken that the hardware or the library relies on. */
    kError,
};

/** Why a finding has its severity. */
enum class Category : std::uint8_t {
    /** The state of the hardware differs from what the operation needs. */
    kProtocol,
    /** An assertion of the library fails. */
    kApiContract,
    /** A register or a program comes from elsewhere, and the analysis cannot tell whether it is the same. */
    kUnverifiedValue,
    /** Only some numbers are affected, for example the sign of zero. */
    kNumerical,
    /** The answer depends on data that the thread receives. */
    kInputDependent,
    /** The analysis cannot decide the requirement. */
    kAnalysisLimit,
};

/** Stable names for machine-readable output. */
[[nodiscard]] std::string_view SeverityName(Severity severity);
[[nodiscard]] std::string_view CategoryName(Category category);

/** What the tool says about a rule or about a kind of code that it does not cover. */
struct Rule {
    /** Stable identifier, as in Finding::id and UncoveredCode::id. */
    std::string_view id;
    std::string_view summary;
    /** What the author of a kernel can do about it. */
    std::string_view advice;
};

/** Every rule, followed by every kind of code that the analysis does not cover. */
[[nodiscard]] std::span<const Rule> AllRules();

/** Returns the rule with this identifier, or nullptr. */
[[nodiscard]] const Rule* FindRule(llvm::StringRef id);

/**
 * Selects rules by a comma-separated list of globs, as in Clang-Tidy: a glob that starts with '-' excludes, the last
 * glob that matches wins, and a list that starts with an exclusion begins with all rules.
 */
class RuleFilter {
    struct Entry {
        llvm::GlobPattern pattern;
        bool includes{true};
    };
    std::vector<Entry> entries_;
    bool matches_by_default_{false};

public:
    /** Selects nothing. */
    RuleFilter() = default;

    /** @return An error if a glob is malformed or matches no rule, which is most likely a typing error. */
    [[nodiscard]] static llvm::Expected<RuleFilter> Parse(llvm::StringRef globs);
    [[nodiscard]] static RuleFilter All();

    [[nodiscard]] bool Matches(llvm::StringRef id) const;
};

/** What the user wants to see and to fail on. */
struct DiagnosticPolicy {
    /** Findings of other rules are not printed as text. They still prevent a successful exit status. */
    RuleFilter shown{RuleFilter::All()};
    /** Warnings of these rules count as errors. */
    RuleFilter warnings_as_errors;

    [[nodiscard]] Severity Apply(llvm::StringRef id, Severity severity) const;
};

}  // namespace tt::lint::contract
