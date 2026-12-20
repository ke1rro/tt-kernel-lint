#include "ttkl/check/check_registry.hpp"

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "llvm/Support/Error.h"

#include "ttkl/check/check.hpp"

namespace tt::lint {
namespace {

class StubProvider final : public LintCheck {
    std::vector<CheckInfo> checks_;

public:
    explicit StubProvider(std::vector<CheckInfo> checks) : checks_(std::move(checks)) {}

    [[nodiscard]] std::span<const CheckInfo> Checks() const noexcept override { return checks_; }

    [[nodiscard]] llvm::Error Run(
        clang::ASTContext& /*ast*/,
        const CheckContext& /*context*/,
        std::vector<Diagnostic>& /*diagnostics*/) const override {
        return llvm::Error::success();
    }
};

TEST(CheckModelTest, ParsesAndFormatsFindingConfidence) {
    EXPECT_EQ(FindingConfidenceName(FindingConfidence::kPossible), "possible");
    EXPECT_EQ(FindingConfidenceName(FindingConfidence::kDefinite), "definite");
    EXPECT_EQ(ParseFindingConfidence("possible"), FindingConfidence::kPossible);
    EXPECT_EQ(ParseFindingConfidence("definite"), FindingConfidence::kDefinite);
    EXPECT_EQ(ParseFindingConfidence("POSSIBLE"), std::nullopt);
    EXPECT_EQ(ParseFindingConfidence(""), std::nullopt);
    EXPECT_EQ(ParseFindingConfidence("warning"), std::nullopt);
}

TEST(CheckModelTest, DiagnosticSupportsLexicographicComparison) {
    const Diagnostic base{
        "tt-exu-state",
        SourcePosition{"kernel.cpp", 10, 5},
        "missing init",
        FindingConfidence::kDefinite,
        {DiagnosticNote{SourcePosition{"kernel.cpp", 4, 1}, "origin"}}};
    Diagnostic different_note{base};
    different_note.notes.front().message = "other origin";

    EXPECT_EQ(base, base);
    EXPECT_NE(base, different_note);
    EXPECT_LT(base, different_note);
}

TEST(GlobListTest, EmptyAndDefaultMatchNothing) {
    const GlobList default_globs;
    EXPECT_TRUE(default_globs.empty());
    EXPECT_FALSE(default_globs.Contains("tt-exu-state"));

    const GlobList empty{llvm::cantFail(GlobList::Parse(""))};
    EXPECT_TRUE(empty.empty());
    EXPECT_FALSE(empty.Contains("tt-exu-state"));

    const GlobList commas_only{llvm::cantFail(GlobList::Parse(" , \t , \n "))};
    EXPECT_TRUE(commas_only.empty());
    EXPECT_FALSE(commas_only.Contains("tt-exu-state"));
}

TEST(GlobListTest, MatchesExactAndWildcardPatterns) {
    const GlobList star{llvm::cantFail(GlobList::Parse("*"))};
    EXPECT_FALSE(star.empty());
    EXPECT_TRUE(star.Contains("tt-exu-state"));
    EXPECT_TRUE(star.Contains("anything"));

    const GlobList exact{llvm::cantFail(GlobList::Parse("tt-exu-state"))};
    EXPECT_TRUE(exact.Contains("tt-exu-state"));
    EXPECT_FALSE(exact.Contains("tt-exu-state-extra"));
    EXPECT_FALSE(exact.Contains("tt-exu"));

    const GlobList middle{llvm::cantFail(GlobList::Parse("tt-*-state"))};
    EXPECT_TRUE(middle.Contains("tt-exu-state"));
    EXPECT_TRUE(middle.Contains("tt-dst-state"));
    EXPECT_TRUE(middle.Contains("tt--state"));
    EXPECT_FALSE(middle.Contains("tt-exu-state2"));
    EXPECT_FALSE(middle.Contains("other-exu-state"));

    const GlobList multi_star{llvm::cantFail(GlobList::Parse("*exu*state*, **-exit"))};
    EXPECT_TRUE(multi_star.Contains("tt-exu-state"));
    EXPECT_TRUE(multi_star.Contains("exustate"));
    EXPECT_TRUE(multi_star.Contains("tt-kernel-exit"));
    EXPECT_FALSE(multi_star.Contains("tt-dst-lifecycle"));
}

TEST(GlobListTest, EvaluatesOrderAndNegationLeftToRight) {
    const GlobList subset{llvm::cantFail(GlobList::Parse(" -*, tt-exu-*, tt-dst-* , -tt-exu-exit "))};
    EXPECT_TRUE(subset.Contains("tt-exu-state"));
    EXPECT_TRUE(subset.Contains("tt-dst-lifecycle"));
    EXPECT_FALSE(subset.Contains("tt-exu-exit"));
    EXPECT_FALSE(subset.Contains("tt-dest-acc"));

    const GlobList re_enabled{llvm::cantFail(GlobList::Parse("*,-tt-*,tt-kernel-exit"))};
    EXPECT_TRUE(re_enabled.Contains("other-check"));
    EXPECT_FALSE(re_enabled.Contains("tt-exu-state"));
    EXPECT_TRUE(re_enabled.Contains("tt-kernel-exit"));

    const GlobList trailing_negation{llvm::cantFail(GlobList::Parse("tt-exu-state,-*"))};
    EXPECT_FALSE(trailing_negation.Contains("tt-exu-state"));
}

TEST(GlobListTest, RejectsInvalidPatterns) {
    const std::array<std::string_view, 8> invalid_patterns{
        "-",
        "tt-exu-state, -",
        "- tt-exu-state",
        "TT-EXU-*",
        "tt-exu?",
        "tt-[a-z]",
        "tt_exu_state",
        "tt/exu",
    };

    for (const std::string_view pattern : invalid_patterns) {
        SCOPED_TRACE(std::string{pattern});
        llvm::Expected<GlobList> parsed{GlobList::Parse(pattern)};
        ASSERT_FALSE(static_cast<bool>(parsed));
        llvm::consumeError(parsed.takeError());
    }
}

TEST(CheckRegistryTest, SortsChecksAndDeduplicatesProviders) {
    CheckRegistry registry;
    auto dataflow = std::make_unique<StubProvider>(std::vector<CheckInfo>{
        {"tt-kernel-exit", "exit guard"},
        {"tt-exu-state", "exu state"},
        {"tt-dst-lifecycle", "dst lifecycle"},
        {"tt-dest-acc", "dest acc"},
    });
    const LintCheck* dataflow_ptr{dataflow.get()};
    ASSERT_FALSE(static_cast<bool>(registry.Register(std::move(dataflow))));

    auto extra = std::make_unique<StubProvider>(std::vector<CheckInfo>{
        {"tt-deprecated-api", "deprecated api"},
    });
    const LintCheck* extra_ptr{extra.get()};
    ASSERT_FALSE(static_cast<bool>(registry.Register(std::move(extra))));

    const std::vector<CheckInfo> all{registry.AllChecks()};
    ASSERT_EQ(all.size(), 5U);
    EXPECT_EQ(all[0].name, "tt-deprecated-api");
    EXPECT_EQ(all[1].name, "tt-dest-acc");
    EXPECT_EQ(all[2].name, "tt-dst-lifecycle");
    EXPECT_EQ(all[3].name, "tt-exu-state");
    EXPECT_EQ(all[4].name, "tt-kernel-exit");

    const GlobList two_dataflow{llvm::cantFail(GlobList::Parse("tt-exu-state,tt-kernel-exit"))};
    const std::vector<CheckInfo> enabled_checks{registry.EnabledChecks(two_dataflow)};
    ASSERT_EQ(enabled_checks.size(), 2U);
    EXPECT_EQ(enabled_checks[0].name, "tt-exu-state");
    EXPECT_EQ(enabled_checks[1].name, "tt-kernel-exit");

    const std::vector<const LintCheck*> enabled_providers{registry.EnabledProviders(two_dataflow)};
    ASSERT_EQ(enabled_providers.size(), 1U);
    EXPECT_EQ(enabled_providers[0], dataflow_ptr);

    const GlobList all_glob{llvm::cantFail(GlobList::Parse("*"))};
    const std::vector<const LintCheck*> all_providers{registry.EnabledProviders(all_glob)};
    ASSERT_EQ(all_providers.size(), 2U);
    EXPECT_EQ(all_providers[0], dataflow_ptr);
    EXPECT_EQ(all_providers[1], extra_ptr);

    const GlobList none_glob{llvm::cantFail(GlobList::Parse("-*"))};
    EXPECT_TRUE(registry.EnabledChecks(none_glob).empty());
    EXPECT_TRUE(registry.EnabledProviders(none_glob).empty());
}

TEST(CheckRegistryTest, RejectsInvalidRegistrations) {
    CheckRegistry registry;

    llvm::Error null_err{registry.Register(nullptr)};
    ASSERT_TRUE(static_cast<bool>(null_err));
    llvm::consumeError(std::move(null_err));

    llvm::Error empty_err{registry.Register(std::make_unique<StubProvider>(std::vector<CheckInfo>{}))};
    ASSERT_TRUE(static_cast<bool>(empty_err));
    llvm::consumeError(std::move(empty_err));

    llvm::Error invalid_name_err{
        registry.Register(std::make_unique<StubProvider>(std::vector<CheckInfo>{{"-bad-name", "desc"}}))};
    ASSERT_TRUE(static_cast<bool>(invalid_name_err));
    llvm::consumeError(std::move(invalid_name_err));

    llvm::Error dup_in_provider{registry.Register(
        std::make_unique<StubProvider>(std::vector<CheckInfo>{
            {"tt-exu-state", "first"},
            {"tt-exu-state", "second"},
        }))};
    ASSERT_TRUE(static_cast<bool>(dup_in_provider));
    llvm::consumeError(std::move(dup_in_provider));

    ASSERT_FALSE(
        static_cast<bool>(
            registry.Register(std::make_unique<StubProvider>(std::vector<CheckInfo>{{"tt-exu-state", "first"}}))));

    llvm::Error dup_across_providers{
        registry.Register(std::make_unique<StubProvider>(std::vector<CheckInfo>{{"tt-exu-state", "second"}}))};
    ASSERT_TRUE(static_cast<bool>(dup_across_providers));
    llvm::consumeError(std::move(dup_across_providers));

    const CheckRegistry defaults{CheckRegistry::CreateDefault()};
    const std::vector<CheckInfo> default_checks{defaults.AllChecks()};
    ASSERT_EQ(default_checks.size(), 4U);
    EXPECT_EQ(default_checks[0].name, "tt-dest-acc");
    EXPECT_EQ(default_checks[1].name, "tt-dst-lifecycle");
    EXPECT_EQ(default_checks[2].name, "tt-exu-state");
    EXPECT_EQ(default_checks[3].name, "tt-kernel-exit");
}

}  // namespace
}  // namespace tt::lint
