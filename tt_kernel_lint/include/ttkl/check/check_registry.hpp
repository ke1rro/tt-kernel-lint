#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "llvm/Support/Error.h"

#include "ttkl/check/check.hpp"

namespace tt::lint {

/**
 * Comma-separated check name glob filter following clang-tidy semantics.
 *
 * Patterns are evaluated left to right after trimming ASCII whitespace; empty comma-separated entries are ignored.
 * A leading '-' negates a pattern, and '*' matches any substring (including empty). Only `[a-z0-9-*]` characters are
 * permitted in pattern bodies.
 */
class GlobList {
    struct Entry {
        std::string pattern;
        bool is_positive{true};
    };

    std::vector<Entry> entries_;

public:
    GlobList() = default;

    [[nodiscard]] static llvm::Expected<GlobList> Parse(std::string_view globs);

    /** Whether `name` is matched by this glob list (last matching pattern wins; default false). */
    [[nodiscard]] bool Contains(std::string_view name) const noexcept;

    [[nodiscard]] bool empty() const noexcept { return entries_.empty(); }
};

/** Owns registered LintCheck providers and resolves enabled checks/providers against a GlobList. */
class CheckRegistry {
    std::vector<std::unique_ptr<LintCheck>> providers_;

public:
    CheckRegistry() = default;

    /** Builds the default check registry for the CLI. */
    [[nodiscard]] static CheckRegistry CreateDefault();

    /** Registers a check provider; rejects null providers, empty check lists, invalid names, or duplicates. */
    [[nodiscard]] llvm::Error Register(std::unique_ptr<LintCheck> check);

    /** All registered logical checks, sorted ascending by name. */
    [[nodiscard]] std::vector<CheckInfo> AllChecks() const;

    /** Registered logical checks matched by `checks`, sorted ascending by name. */
    [[nodiscard]] std::vector<CheckInfo> EnabledChecks(const GlobList& checks) const;

    /** Providers that declare at least one check matched by `checks`, in registration order without duplicates. */
    [[nodiscard]] std::vector<const LintCheck*> EnabledProviders(const GlobList& checks) const;
};

}  // namespace tt::lint
