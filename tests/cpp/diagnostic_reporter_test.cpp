#include "ttkl/cli/diagnostic_reporter.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "llvm/Support/Error.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/check/check.hpp"
#include "ttkl/check/check_registry.hpp"
#include "ttkl/source_position.hpp"

namespace tt::lint {
namespace {

[[nodiscard]] Diagnostic MakeSampleDiagnostic(
    std::string check_name = "tt-exu-state",
    SourcePosition location = {"/repo/kernels/add.cpp", 42, 5},
    std::string message = "'add_tiles' requires 'fpu' to be clean",
    FindingConfidence confidence = FindingConfidence::kDefinite,
    std::vector<DiagnosticNote> notes = {}) {
    return Diagnostic{std::move(check_name), std::move(location), std::move(message), confidence, std::move(notes)};
}

TEST(DiagnosticReporterTest, DeduplicatesIdenticalDiagnosticsAcrossContexts) {
    DiagnosticReporter reporter{llvm::cantFail(GlobList::Parse("")), FindingConfidence::kPossible};

    const Diagnostic shared{MakeSampleDiagnostic(
        "tt-dst-lifecycle",
        {"/repo/kernels/add.cpp", 33, 5},
        "'add_tiles' requires 'dst_math' to be 'held'",
        FindingConfidence::kDefinite,
        {DiagnosticNote{std::nullopt, "acquire 'dst_math' first"}})};

    reporter.Add(shared, "add_compute/0 unpack");
    reporter.Add(shared, "add_compute/0 math");
    reporter.Add(shared, "add_compute/0 math");

    Diagnostic different_note{shared};
    different_note.notes.front().message = "different hint";
    reporter.Add(different_note, "add_compute/0 pack");

    const std::vector<ReportedDiagnostic> finalized{reporter.Finalize()};
    ASSERT_EQ(finalized.size(), 2U);

    EXPECT_EQ(finalized[0].diagnostic.notes.front().message, "acquire 'dst_math' first");
    EXPECT_EQ(finalized[0].contexts, (std::vector<std::string>{"add_compute/0 math", "add_compute/0 unpack"}));
    EXPECT_EQ(finalized[0].level, DiagnosticLevel::kWarning);

    EXPECT_EQ(finalized[1].diagnostic.notes.front().message, "different hint");
    EXPECT_EQ(finalized[1].contexts, (std::vector<std::string>{"add_compute/0 pack"}));
}

TEST(DiagnosticReporterTest, FiltersByMinConfidenceAndPromotesWarningsAsErrors) {
    const GlobList werror{llvm::cantFail(GlobList::Parse("tt-exu-*,-tt-exu-minor"))};

    {
        DiagnosticReporter reporter{werror, FindingConfidence::kDefinite};
        reporter.Add(
            MakeSampleDiagnostic("tt-exu-state", {"/a.cpp", 10, 1}, "possible issue", FindingConfidence::kPossible),
            "k/0 math");
        reporter.Add(
            MakeSampleDiagnostic("tt-exu-state", {"/a.cpp", 20, 1}, "definite issue", FindingConfidence::kDefinite),
            "k/0 math");
        reporter.Add(
            MakeSampleDiagnostic("tt-exu-minor", {"/a.cpp", 30, 1}, "negated werror", FindingConfidence::kDefinite),
            "k/0 math");

        const std::vector<ReportedDiagnostic> finalized{reporter.Finalize()};
        ASSERT_EQ(finalized.size(), 2U);
        EXPECT_EQ(finalized[0].diagnostic.location.line, 20U);
        EXPECT_EQ(finalized[0].level, DiagnosticLevel::kError);
        EXPECT_EQ(finalized[1].diagnostic.location.line, 30U);
        EXPECT_EQ(finalized[1].level, DiagnosticLevel::kWarning);
    }

    {
        DiagnosticReporter reporter{werror, FindingConfidence::kPossible};
        reporter.Add(
            MakeSampleDiagnostic("tt-exu-state", {"/a.cpp", 10, 1}, "possible issue", FindingConfidence::kPossible),
            "k/0 math");
        const std::vector<ReportedDiagnostic> finalized{reporter.Finalize()};
        ASSERT_EQ(finalized.size(), 1U);
        EXPECT_EQ(finalized[0].level, DiagnosticLevel::kError);
    }
}

TEST(DiagnosticReporterTest, SortsDeterministicallyByLocationThenCheckAndMessage) {
    DiagnosticReporter reporter{llvm::cantFail(GlobList::Parse("")), FindingConfidence::kPossible};

    reporter.Add(MakeSampleDiagnostic("tt-exu-state", {"/b.cpp", 5, 1}, "msg"), "c");
    reporter.Add(MakeSampleDiagnostic("tt-kernel-exit", {"/a.cpp", 10, 5}, "msg"), "c");
    reporter.Add(MakeSampleDiagnostic("tt-dst-lifecycle", {"/a.cpp", 10, 5}, "msg"), "c");
    reporter.Add(MakeSampleDiagnostic("tt-exu-state", {"/a.cpp", 2, 1}, "msg"), "c");

    const std::vector<ReportedDiagnostic> finalized{reporter.Finalize()};
    ASSERT_EQ(finalized.size(), 4U);
    EXPECT_EQ(finalized[0].diagnostic.location, (SourcePosition{"/a.cpp", 2, 1}));
    EXPECT_EQ(finalized[1].diagnostic.location, (SourcePosition{"/a.cpp", 10, 5}));
    EXPECT_EQ(finalized[1].diagnostic.check_name, "tt-dst-lifecycle");
    EXPECT_EQ(finalized[2].diagnostic.location, (SourcePosition{"/a.cpp", 10, 5}));
    EXPECT_EQ(finalized[2].diagnostic.check_name, "tt-kernel-exit");
    EXPECT_EQ(finalized[3].diagnostic.location, (SourcePosition{"/b.cpp", 5, 1}));
}

TEST(DiagnosticReporterTest, RendersClangCompatibleText) {
    const std::vector<ReportedDiagnostic> diagnostics{
        ReportedDiagnostic{
            MakeSampleDiagnostic(
                "tt-exu-state",
                {"/src/kernels/add.cpp", 42, 5},
                "'add_tiles' requires 'fpu' to be clean",
                FindingConfidence::kDefinite,
                {
                    DiagnosticNote{SourcePosition{"/src/kernels/add.cpp", 27, 5}, "originated here"},
                    DiagnosticNote{std::nullopt, "call 'reduce_uninit' to clean 'fpu'"},
                }),
            DiagnosticLevel::kError,
            {"add_compute/0 math", "add_compute/0 unpack"}},
    };

    std::string text;
    llvm::raw_string_ostream stream{text};
    RenderText(diagnostics, stream);

    const std::string expected{
        "/src/kernels/add.cpp:42:5: error: 'add_tiles' requires 'fpu' to be clean [tt-exu-state]\n"
        "  contexts: add_compute/0 math, add_compute/0 unpack\n"
        "/src/kernels/add.cpp:27:5: note: originated here\n"
        "note: call 'reduce_uninit' to clean 'fpu'\n"};
    EXPECT_EQ(text, expected);

    std::string empty_text;
    llvm::raw_string_ostream empty_stream{empty_text};
    RenderText({}, empty_stream);
    EXPECT_TRUE(empty_text.empty());
}

TEST(DiagnosticReporterTest, RendersValidVersionedJson) {
    const std::vector<ReportedDiagnostic> diagnostics{
        ReportedDiagnostic{
            MakeSampleDiagnostic(
                "tt-exu-state",
                {"/src/kernels/add.cpp", 42, 5},
                "missing init",
                FindingConfidence::kPossible,
                {
                    DiagnosticNote{SourcePosition{"/src/kernels/add.cpp", 20, 1}, "set here"},
                    DiagnosticNote{std::nullopt, "context note"},
                }),
            DiagnosticLevel::kWarning,
            {"add_compute/0 math"}},
    };
    const RunSummary summary{
        .contexts = 3, .analyzed = 3, .skipped_commands = 1, .failed = 0, .warnings = 1, .errors = 0};

    std::string output;
    llvm::raw_string_ostream stream{output};
    RenderJson(diagnostics, summary, stream);

    const llvm::json::Value parsed = llvm::cantFail(llvm::json::parse(output));
    const llvm::json::Object* root{parsed.getAsObject()};
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(root->getInteger("version"), 1);

    const llvm::json::Array* items{root->getArray("diagnostics")};
    ASSERT_NE(items, nullptr);
    ASSERT_EQ(items->size(), 1U);
    const llvm::json::Object* first{(*items)[0].getAsObject()};
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->getString("check"), "tt-exu-state");
    EXPECT_EQ(first->getString("level"), "warning");
    EXPECT_EQ(first->getString("confidence"), "possible");
    EXPECT_EQ(first->getString("message"), "missing init");

    const llvm::json::Object* loc{first->getObject("location")};
    ASSERT_NE(loc, nullptr);
    EXPECT_EQ(loc->getString("file"), "/src/kernels/add.cpp");
    EXPECT_EQ(loc->getInteger("line"), 42);
    EXPECT_EQ(loc->getInteger("column"), 5);

    const llvm::json::Array* notes{first->getArray("notes")};
    ASSERT_NE(notes, nullptr);
    ASSERT_EQ(notes->size(), 2U);
    EXPECT_NE((*notes)[0].getAsObject()->getObject("location"), nullptr);
    EXPECT_EQ((*notes)[1].getAsObject()->get("location")->kind(), llvm::json::Value::Null);

    const llvm::json::Object* summary_obj{root->getObject("summary")};
    ASSERT_NE(summary_obj, nullptr);
    EXPECT_EQ(summary_obj->getInteger("contexts"), 3);
    EXPECT_EQ(summary_obj->getInteger("analyzed"), 3);
    EXPECT_EQ(summary_obj->getInteger("skipped_commands"), 1);
    EXPECT_EQ(summary_obj->getInteger("failed"), 0);
    EXPECT_EQ(summary_obj->getInteger("warnings"), 1);
    EXPECT_EQ(summary_obj->getInteger("errors"), 0);
}

TEST(DiagnosticReporterTest, RendersValidSarif210) {
    const std::vector<CheckInfo> rules{
        {"tt-dst-lifecycle", "DST register lifecycle check"},
        {"tt-exu-state", "EXU state precondition check"},
    };
    const std::vector<ReportedDiagnostic> diagnostics{
        ReportedDiagnostic{
            MakeSampleDiagnostic(
                "tt-exu-state",
                {"/src/my kernels/add.cpp", 42, 5},
                "missing init",
                FindingConfidence::kDefinite,
                {
                    DiagnosticNote{SourcePosition{"/src/my kernels/add.cpp", 10, 3}, "origin here"},
                    DiagnosticNote{std::nullopt, "run startup first"},
                }),
            DiagnosticLevel::kError,
            {"add_compute/0 math", "add_compute/0 unpack"}},
        ReportedDiagnostic{
            MakeSampleDiagnostic("tt-custom-unlisted", {"relative/kernel.cpp", 7, 0}, "custom warning"),
            DiagnosticLevel::kWarning,
            {}},
    };

    std::string output;
    llvm::raw_string_ostream stream{output};
    RenderSarif(diagnostics, rules, stream);

    const llvm::json::Value parsed = llvm::cantFail(llvm::json::parse(output));
    const llvm::json::Object* root{parsed.getAsObject()};
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(root->getString("version"), "2.1.0");
    EXPECT_EQ(root->getString("$schema"), "https://json.schemastore.org/sarif-2.1.0.json");

    const llvm::json::Array* runs{root->getArray("runs")};
    ASSERT_NE(runs, nullptr);
    ASSERT_EQ(runs->size(), 1U);
    const llvm::json::Object* run{(*runs)[0].getAsObject()};
    ASSERT_NE(run, nullptr);

    const llvm::json::Object* driver{run->getObject("tool")->getObject("driver")};
    ASSERT_NE(driver, nullptr);
    EXPECT_EQ(driver->getString("name"), "ttkl");

    const llvm::json::Array* sarif_rules{driver->getArray("rules")};
    ASSERT_NE(sarif_rules, nullptr);
    ASSERT_EQ(sarif_rules->size(), 3U);
    EXPECT_EQ((*sarif_rules)[1].getAsObject()->getString("id"), "tt-exu-state");
    EXPECT_EQ(
        (*sarif_rules)[1].getAsObject()->getObject("shortDescription")->getString("text"),
        "EXU state precondition check");
    EXPECT_EQ((*sarif_rules)[2].getAsObject()->getString("id"), "tt-custom-unlisted");

    const llvm::json::Array* results{run->getArray("results")};
    ASSERT_NE(results, nullptr);
    ASSERT_EQ(results->size(), 2U);

    const llvm::json::Object* first{(*results)[0].getAsObject()};
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->getString("ruleId"), "tt-exu-state");
    EXPECT_EQ(first->getInteger("ruleIndex"), 1);
    EXPECT_EQ(first->getString("level"), "error");
    EXPECT_EQ(first->getObject("message")->getString("text"), "missing init\nnote: run startup first");

    const llvm::json::Object* phys{(*first->getArray("locations"))[0].getAsObject()->getObject("physicalLocation")};
    ASSERT_NE(phys, nullptr);
    EXPECT_EQ(phys->getObject("artifactLocation")->getString("uri"), "file:///src/my%20kernels/add.cpp");
    EXPECT_EQ(phys->getObject("region")->getInteger("startLine"), 42);
    EXPECT_EQ(phys->getObject("region")->getInteger("startColumn"), 5);

    const llvm::json::Array* related{first->getArray("relatedLocations")};
    ASSERT_NE(related, nullptr);
    ASSERT_EQ(related->size(), 1U);
    EXPECT_EQ((*related)[0].getAsObject()->getInteger("id"), 1);
    EXPECT_EQ((*related)[0].getAsObject()->getObject("message")->getString("text"), "origin here");

    const llvm::json::Object* props{first->getObject("properties")};
    ASSERT_NE(props, nullptr);
    EXPECT_EQ(props->getString("confidence"), "definite");
    ASSERT_EQ(props->getArray("contexts")->size(), 2U);

    const llvm::json::Object* second{(*results)[1].getAsObject()};
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(second->getInteger("ruleIndex"), 2);
    const llvm::json::Object* second_phys{
        (*second->getArray("locations"))[0].getAsObject()->getObject("physicalLocation")};
    EXPECT_EQ(second_phys->getObject("artifactLocation")->getString("uri"), "relative/kernel.cpp");
    EXPECT_EQ(second_phys->getObject("region")->getInteger("startLine"), 7);
    EXPECT_EQ(second_phys->getObject("region")->get("startColumn"), nullptr);
}

}  // namespace
}  // namespace tt::lint
