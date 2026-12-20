#include "ttkl/cli/runner.hpp"

#include <array>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "clang/Frontend/ASTUnit.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/capture.hpp"
#include "ttkl/check/check.hpp"
#include "ttkl/check/check_registry.hpp"
#include "ttkl/cli/config.hpp"
#include "ttkl/compilation_ctx.hpp"
#include "ttkl/source_position.hpp"

namespace tt::lint {
namespace {

[[nodiscard]] Context MakeContext(
    std::string name, std::string variant, ThreadRole role, std::string source_file = "/repo/trisck.cc") {
    return Context{
        KernelId{std::move(name), std::move(variant), role},
        CompileCommand{"/repo/build", std::move(source_file), {"g++", "-c", "trisck.cc"}}};
}

[[nodiscard]] ParsedContext BuildInMemoryAst(std::string_view code, std::string_view file_name = "/repo/trisck.cc") {
    std::unique_ptr<clang::ASTUnit> ast{clang::tooling::buildASTFromCodeWithArgs(code, {"-std=c++20"}, file_name)};
    EXPECT_NE(ast, nullptr);
    return ParsedContext{std::move(ast), /*clang_errors=*/0, /*clang_warnings=*/0};
}

class RecordingProvider final : public LintCheck {
    static constexpr std::array<CheckInfo, 3> kChecks{{
        {"tt-exu-state", "EXU precondition check"},
        {"tt-dst-lifecycle", "DST register lifecycle check"},
        {"tt-dest-acc", "dest_acc mode check"},
    }};

    std::function<llvm::Error(clang::ASTContext&, const CheckContext&, std::vector<Diagnostic>&)> callback_;

public:
    explicit RecordingProvider(
        std::function<llvm::Error(clang::ASTContext&, const CheckContext&, std::vector<Diagnostic>&)> callback) :
        callback_(std::move(callback)) {}

    [[nodiscard]] std::span<const CheckInfo> Checks() const noexcept override { return kChecks; }

    [[nodiscard]] llvm::Error Run(
        clang::ASTContext& ast, const CheckContext& context, std::vector<Diagnostic>& diagnostics) const override {
        return callback_(ast, context, diagnostics);
    }
};

TEST(RunnerTest, FormatsContextLabelsWithAndWithoutVariant) {
    EXPECT_EQ(FormatContextLabel(KernelId{"add_compute", "8174", ThreadRole::kMath}), "add_compute/8174 math");
    EXPECT_EQ(FormatContextLabel(KernelId{"add_compute", "", ThreadRole::kUnpack}), "add_compute unpack");
    EXPECT_EQ(FormatContextLabel(KernelId{"eltwise", "0", ThreadRole::kPack}), "eltwise/0 pack");
}

TEST(RunnerTest, FindsKernelMainFileAcrossPresumedIncludeLocation) {
    const ParsedContext with_main{BuildInMemoryAst(
        "struct Vec { int x; };\n"
        "Vec operator+(Vec a, Vec b) { return {a.x + b.x}; }\n"
        "#line 1 \"/repo/kernels/compute/add.cpp\"\n"
        "void kernel_main() {}\n",
        "/repo/firmware/trisck.cc")};
    ASSERT_NE(with_main.ast, nullptr);
    EXPECT_EQ(FindKernelMainFile(with_main.ast->getASTContext()), "/repo/kernels/compute/add.cpp");

    const ParsedContext decl_only{BuildInMemoryAst("void kernel_main();\nvoid helper() {}\n")};
    ASSERT_NE(decl_only.ast, nullptr);
    EXPECT_EQ(FindKernelMainFile(decl_only.ast->getASTContext()), std::nullopt);
}

TEST(RunnerTest, RunsChecksWithFilteringDeduplicationConfidenceAndWerror) {
    CheckRegistry registry;
    int run_count{0};
    ASSERT_FALSE(
        static_cast<bool>(registry.Register(
            std::make_unique<RecordingProvider>(
                [&](clang::ASTContext& /*ast*/, const CheckContext& ctx, std::vector<Diagnostic>& out) -> llvm::Error {
                    ++run_count;
                    out.push_back(
                        Diagnostic{
                            "tt-dst-lifecycle",
                            {"/repo/kernels/add.cpp", 33, 5},
                            "missing acquire",
                            FindingConfidence::kDefinite,
                            {}});
                    if (ctx.compilation.kernel().role == ThreadRole::kMath) {
                        out.push_back(
                            Diagnostic{
                                "tt-exu-state",
                                {"/repo/kernels/add.cpp", 42, 5},
                                "fpu not initialized",
                                FindingConfidence::kPossible,
                                {}});
                    }
                    out.push_back(
                        Diagnostic{
                            "tt-dest-acc",
                            {"/repo/kernels/add.cpp", 50, 5},
                            "dest_acc mismatch",
                            FindingConfidence::kDefinite,
                            {}});
                    return llvm::Error::success();
                }))));

    RunnerHooks hooks;
    hooks.load_capture = [](CaptureFormat, llvm::StringRef, const CaptureFilter&) -> llvm::Expected<CaptureResult> {
        CaptureResult result;
        result.contexts.push_back(MakeContext("add_compute", "0", ThreadRole::kUnpack));
        result.contexts.push_back(MakeContext("add_compute", "0", ThreadRole::kMath));
        result.skipped = 1;
        return result;
    };
    hooks.parse_context = [](const Context&, bool, llvm::raw_ostream&) -> llvm::Expected<ParsedContext> {
        return BuildInMemoryAst("void kernel_main() {}");
    };

    {
        LintConfig config;
        config.jit_log = "virtual.log";
        config.checks = "-*,tt-exu-state,tt-dst-lifecycle";
        std::string out_text;
        std::string err_text;
        llvm::raw_string_ostream out{out_text};
        llvm::raw_string_ostream err{err_text};

        const int exit_code{RunLinter(config, registry, out, err, "/repo", hooks)};
        EXPECT_EQ(exit_code, 0);
        EXPECT_EQ(run_count, 2);
        EXPECT_NE(out_text.find("[tt-dst-lifecycle]"), std::string::npos);
        EXPECT_NE(out_text.find("contexts: add_compute/0 math, add_compute/0 unpack"), std::string::npos);
        EXPECT_NE(out_text.find("[tt-exu-state]"), std::string::npos);
        EXPECT_EQ(out_text.find("[tt-dest-acc]"), std::string::npos);
        EXPECT_NE(
            err_text.find("2 context(s) analyzed, 1 command(s) skipped, 0 failed: 2 warning(s), 0 error(s)"),
            std::string::npos);
    }

    {
        LintConfig config;
        config.jit_log = "virtual.log";
        config.checks = "tt-exu-state,tt-dst-lifecycle";
        config.warnings_as_errors = "tt-dst-*";
        config.min_confidence = FindingConfidence::kDefinite;
        std::string out_text;
        std::string err_text;
        llvm::raw_string_ostream out{out_text};
        llvm::raw_string_ostream err{err_text};

        const int exit_code{RunLinter(config, registry, out, err, "/repo", hooks)};
        EXPECT_EQ(exit_code, 1);
        EXPECT_NE(out_text.find("error: missing acquire [tt-dst-lifecycle]"), std::string::npos);
        EXPECT_EQ(out_text.find("[tt-exu-state]"), std::string::npos);
        EXPECT_NE(err_text.find("0 warning(s), 1 error(s)"), std::string::npos);
    }
}

TEST(RunnerTest, RejectsEmptyEnabledCheckSetWithExitCodeTwo) {
    CheckRegistry registry;
    ASSERT_FALSE(
        static_cast<bool>(registry.Register(
            std::make_unique<RecordingProvider>([](clang::ASTContext&, const CheckContext&, std::vector<Diagnostic>&) {
                return llvm::Error::success();
            }))));

    LintConfig config;
    config.jit_log = "virtual.log";
    config.checks = "-*";

    std::string out_text;
    std::string err_text;
    llvm::raw_string_ostream out{out_text};
    llvm::raw_string_ostream err{err_text};

    EXPECT_EQ(RunLinter(config, registry, out, err), 2);
    EXPECT_TRUE(out_text.empty());
    EXPECT_NE(err_text.find("no checks enabled"), std::string::npos);
}

TEST(RunnerTest, SkipsChecksOnClangParseErrorsAndReportsProviderAndCaptureErrors) {
    CheckRegistry registry;
    int provider_calls{0};
    ASSERT_FALSE(
        static_cast<bool>(registry.Register(
            std::make_unique<RecordingProvider>(
                [&](clang::ASTContext&, const CheckContext&, std::vector<Diagnostic>&) -> llvm::Error {
                    ++provider_calls;
                    return llvm::createStringError(llvm::inconvertibleErrorCode(), "solver blew up");
                }))));

    RunnerHooks hooks;
    hooks.load_capture = [](CaptureFormat, llvm::StringRef, const CaptureFilter&) -> llvm::Expected<CaptureResult> {
        CaptureResult result;
        result.contexts.push_back(MakeContext("broken_parse", "0", ThreadRole::kUnpack));
        result.contexts.push_back(MakeContext("broken_provider", "0", ThreadRole::kMath));
        result.skipped = 2;
        result.errors.push_back("bad command in log");
        return result;
    };
    hooks.parse_context = [](const Context& ctx, bool, llvm::raw_ostream&) -> llvm::Expected<ParsedContext> {
        ParsedContext parsed{BuildInMemoryAst("void kernel_main() {}")};
        if (ctx.kernel().name == "broken_parse") {
            parsed.clang_errors = 3;
        }
        return parsed;
    };

    LintConfig config;
    config.jit_log = "virtual.log";
    config.format = OutputFormat::kJson;
    config.quiet = true;

    std::string out_text;
    std::string err_text;
    llvm::raw_string_ostream out{out_text};
    llvm::raw_string_ostream err{err_text};

    const int exit_code{RunLinter(config, registry, out, err, "/repo", hooks)};
    EXPECT_EQ(exit_code, 1);
    EXPECT_EQ(provider_calls, 1);
    EXPECT_NE(err_text.find("bad command in log"), std::string::npos);
    EXPECT_NE(err_text.find("Clang reported 3 error(s); skipping checks"), std::string::npos);
    EXPECT_NE(err_text.find("solver blew up"), std::string::npos);

    const llvm::json::Value parsed = llvm::cantFail(llvm::json::parse(out_text));
    const llvm::json::Object* summary{parsed.getAsObject()->getObject("summary")};
    ASSERT_NE(summary, nullptr);
    EXPECT_EQ(summary->getInteger("contexts"), 2);
    EXPECT_EQ(summary->getInteger("analyzed"), 1);
    EXPECT_EQ(summary->getInteger("skipped_commands"), 2);
    EXPECT_EQ(summary->getInteger("failed"), 3);
}

TEST(RunnerTest, FiltersPositionalSourceFilesAgainstKernelMainDefinitionFile) {
    CheckRegistry registry;
    int analyzed_calls{0};
    ASSERT_FALSE(
        static_cast<bool>(registry.Register(
            std::make_unique<RecordingProvider>(
                [&](clang::ASTContext&, const CheckContext&, std::vector<Diagnostic>&) -> llvm::Error {
                    ++analyzed_calls;
                    return llvm::Error::success();
                }))));

    RunnerHooks hooks;
    hooks.load_capture = [](CaptureFormat, llvm::StringRef, const CaptureFilter&) -> llvm::Expected<CaptureResult> {
        CaptureResult result;
        result.contexts.push_back(
            MakeContext("add_compute", "0", ThreadRole::kMath, "/repo/tt_metal/hw/firmware/src/tt-1xx/trisck.cc"));
        return result;
    };
    hooks.parse_context = [](const Context&, bool, llvm::raw_ostream&) -> llvm::Expected<ParsedContext> {
        return BuildInMemoryAst(
            "#line 1 \"/repo/kernels/compute/add_compute.cpp\"\nvoid kernel_main() {}\n",
            "/repo/tt_metal/hw/firmware/src/tt-1xx/trisck.cc");
    };

    {
        LintConfig config;
        config.jit_log = "virtual.log";
        config.source_files = {"compute/add_compute.cpp"};
        config.quiet = true;
        std::string out_text;
        std::string err_text;
        llvm::raw_string_ostream out{out_text};
        llvm::raw_string_ostream err{err_text};

        EXPECT_EQ(RunLinter(config, registry, out, err, "/repo", hooks), 0);
        EXPECT_EQ(analyzed_calls, 1);
        EXPECT_TRUE(err_text.empty());
    }

    {
        LintConfig config;
        config.jit_log = "virtual.log";
        config.source_files = {"compute/different_kernel.cpp"};
        config.quiet = true;
        std::string out_text;
        std::string err_text;
        llvm::raw_string_ostream out{out_text};
        llvm::raw_string_ostream err{err_text};

        EXPECT_EQ(RunLinter(config, registry, out, err, "/repo", hooks), 1);
        EXPECT_EQ(analyzed_calls, 1);
        EXPECT_NE(err_text.find("source file filter"), std::string::npos);
    }
}

TEST(RunnerTest, QuietModeProducesStrictJsonAndSarifWithEmptyStderr) {
    CheckRegistry registry;
    ASSERT_FALSE(
        static_cast<bool>(registry.Register(
            std::make_unique<RecordingProvider>(
                [](clang::ASTContext&, const CheckContext&, std::vector<Diagnostic>& out) -> llvm::Error {
                    out.push_back(
                        Diagnostic{
                            "tt-exu-state", {"/repo/add.cpp", 10, 2}, "needs init", FindingConfidence::kDefinite, {}});
                    return llvm::Error::success();
                }))));

    RunnerHooks hooks;
    hooks.load_capture = [](CaptureFormat, llvm::StringRef, const CaptureFilter&) -> llvm::Expected<CaptureResult> {
        CaptureResult result;
        result.contexts.push_back(MakeContext("add", "0", ThreadRole::kMath));
        return result;
    };
    hooks.parse_context = [](const Context&, bool, llvm::raw_ostream&) -> llvm::Expected<ParsedContext> {
        return BuildInMemoryAst("void kernel_main() {}");
    };

    for (const OutputFormat format : {OutputFormat::kJson, OutputFormat::kSarif}) {
        LintConfig config;
        config.jit_log = "virtual.log";
        config.format = format;
        config.quiet = true;

        std::string out_text;
        std::string err_text;
        llvm::raw_string_ostream out{out_text};
        llvm::raw_string_ostream err{err_text};

        EXPECT_EQ(RunLinter(config, registry, out, err, "/repo", hooks), 0);
        EXPECT_TRUE(err_text.empty()) << err_text;
        llvm::Expected<llvm::json::Value> parsed{llvm::json::parse(out_text)};
        ASSERT_TRUE(static_cast<bool>(parsed)) << llvm::toString(parsed.takeError());
    }
}

TEST(RunnerTest, SkipsNonMatchingWrapperBeforeParseAndMatchesParallelOutput) {
    llvm::SmallString<256> temp_root;
    ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("ttkl-runner-filter", temp_root));
    struct Cleanup {
        llvm::SmallString<256>& dir;
        ~Cleanup() {
            if (!dir.empty()) {
                EXPECT_FALSE(llvm::sys::fs::remove_directories(dir));
            }
        }
    } cleanup{temp_root};

    const auto write_wrapper = [&](llvm::StringRef kernel_dir, llvm::StringRef source_path) {
        llvm::SmallString<256> trisc_dir{temp_root};
        llvm::sys::path::append(trisc_dir, kernel_dir, "trisc1");
        ASSERT_FALSE(llvm::sys::fs::create_directories(trisc_dir));
        llvm::SmallString<256> wrapper{temp_root};
        llvm::sys::path::append(wrapper, kernel_dir, "chlkc_math.cpp");
        std::error_code ec;
        llvm::raw_fd_ostream out{wrapper, ec};
        ASSERT_FALSE(ec) << ec.message();
        out << "#define TRISC_MATH\n#include \"defines_generated.h\"\nvoid kernel_main();\n#include \"" << source_path
            << "\"\n";
    };
    write_wrapper("alpha", "/repo/kernels/alpha.cpp");
    write_wrapper("beta", "/repo/kernels/beta.cpp");

    const auto make_ctx = [&](std::string name, llvm::StringRef subdir) {
        llvm::SmallString<256> trisc_dir{temp_root};
        llvm::sys::path::append(trisc_dir, subdir, "trisc1");
        return Context{
            KernelId{std::move(name), "0", ThreadRole::kMath},
            CompileCommand{std::string{trisc_dir}, "/repo/trisck.cc", {"g++", "-I..", "-c", "/repo/trisck.cc"}}};
    };

    CheckRegistry registry;
    ASSERT_FALSE(
        static_cast<bool>(registry.Register(
            std::make_unique<RecordingProvider>(
                [](clang::ASTContext&, const CheckContext& ctx, std::vector<Diagnostic>& out) -> llvm::Error {
                    out.push_back(
                        Diagnostic{
                            "tt-exu-state",
                            {"/repo/kernels/" + ctx.compilation.kernel().name + ".cpp", 10, 4},
                            "missing init in " + ctx.compilation.kernel().name,
                            FindingConfidence::kDefinite,
                            {}});
                    return llvm::Error::success();
                }))));

    std::mutex parsed_mutex;
    std::set<std::string> parsed_names;

    RunnerHooks hooks;
    hooks.load_capture = [&](CaptureFormat, llvm::StringRef, const CaptureFilter&) -> llvm::Expected<CaptureResult> {
        CaptureResult result;
        result.contexts.push_back(make_ctx("alpha", "alpha"));
        result.contexts.push_back(make_ctx("beta", "beta"));
        return result;
    };
    hooks.parse_context = [&](const Context& ctx, bool, llvm::raw_ostream&) -> llvm::Expected<ParsedContext> {
        {
            const std::scoped_lock lock{parsed_mutex};
            parsed_names.insert(ctx.kernel().name);
        }
        const std::string code{"#line 1 \"/repo/kernels/" + ctx.kernel().name + ".cpp\"\nvoid kernel_main() {}\n"};
        return BuildInMemoryAst(code, "/repo/trisck.cc");
    };

    {
        LintConfig config;
        config.jit_log = "virtual.log";
        config.source_files = {"alpha.cpp"};
        config.format = OutputFormat::kJson;
        config.quiet = true;
        std::string out_text;
        std::string err_text;
        llvm::raw_string_ostream out{out_text};
        llvm::raw_string_ostream err{err_text};

        EXPECT_EQ(RunLinter(config, registry, out, err, "/repo", hooks), 0);
        EXPECT_TRUE(err_text.empty());
        EXPECT_EQ(parsed_names, (std::set<std::string>{"alpha"}));
    }

    {
        LintConfig seq_cfg;
        seq_cfg.jit_log = "virtual.log";
        seq_cfg.format = OutputFormat::kJson;
        seq_cfg.quiet = true;
        seq_cfg.jobs = 1U;
        std::string seq_out;
        std::string seq_err;
        llvm::raw_string_ostream seq_out_s{seq_out};
        llvm::raw_string_ostream seq_err_s{seq_err};
        EXPECT_EQ(RunLinter(seq_cfg, registry, seq_out_s, seq_err_s, "/repo", hooks), 0);

        LintConfig par_cfg{seq_cfg};
        par_cfg.jobs = 4U;
        std::string par_out;
        std::string par_err;
        llvm::raw_string_ostream par_out_s{par_out};
        llvm::raw_string_ostream par_err_s{par_err};
        EXPECT_EQ(RunLinter(par_cfg, registry, par_out_s, par_err_s, "/repo", hooks), 0);

        EXPECT_EQ(seq_out, par_out);
        EXPECT_EQ(seq_err, par_err);
    }
}

#ifdef TTKL_SOURCE_DIR

std::string JoinPath(llvm::StringRef base, llvm::StringRef first, llvm::StringRef second = {}) {
    llvm::SmallString<256> path{base};
    llvm::sys::path::append(path, first);
    if (!second.empty()) {
        llvm::sys::path::append(path, second);
    }
    return std::string{path};
}

std::string ReadTextFile(const std::string& path) {
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer{llvm::MemoryBuffer::getFile(path)};
    return buffer ? std::string{(*buffer)->getBuffer()} : std::string{};
}

void WriteTextFile(const std::string& path, std::string_view contents) {
    ASSERT_FALSE(llvm::sys::fs::create_directories(llvm::sys::path::parent_path(path)));
    std::error_code error;
    llvm::raw_fd_ostream stream{path, error};
    ASSERT_FALSE(error) << path << ": " << error.message();
    stream << contents;
}

void ReplaceAll(std::string& text, std::string_view from, std::string_view to) {
    for (std::size_t pos{text.find(from)}; pos != std::string::npos; pos = text.find(from, pos + to.size())) {
        text.replace(pos, from.size(), to);
    }
}

TEST(RunnerIntegrationTest, RunsEndToEndOnWormholeSfpiCapture) {
    const char* sfpi_root{std::getenv("TTKL_SFPI_ROOT")};
    if (sfpi_root == nullptr || *sfpi_root == '\0') {
        GTEST_SKIP() << "set TTKL_SFPI_ROOT to an SFPI 7.90.0 installation";
    }
    const std::string source_dir{TTKL_SOURCE_DIR};
    const std::string metal_root{JoinPath(source_dir, "tt-metal")};
    if (!llvm::sys::fs::exists(JoinPath(metal_root, "tt_metal/hw/firmware/src/tt-1xx/trisck.cc"))) {
        GTEST_SKIP() << "the tt-metal submodule is not checked out";
    }

    llvm::SmallString<256> capture_dir;
    ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("ttkl-runner-e2e", capture_dir));
    struct DirCleanup {
        llvm::SmallString<256>& dir;
        ~DirCleanup() {
            if (!dir.empty()) {
                EXPECT_FALSE(llvm::sys::fs::remove_directories(dir));
            }
        }
    } cleanup{capture_dir};

    const std::string kernel_dir{
        JoinPath(capture_dir, "cache/5032861097226391347/kernels/add_compute/8174652301937721")};
    const std::string kernel_source{JoinPath(source_dir, "example_kernel/device/compute/add_compute.cpp")};
    const std::string fixture_dir{JoinPath(source_dir, "tests/fixtures/wormhole_add_compute")};

    WriteTextFile(JoinPath(kernel_dir, "defines_generated.h"), "#pragma once\n");
    WriteTextFile(
        JoinPath(kernel_dir, "chlkc_descriptors.h"), ReadTextFile(JoinPath(fixture_dir, "chlkc_descriptors.h")));
    for (const auto& [file, define] : {
             std::pair{"chlkc_unpack.cpp", "TRISC_UNPACK"},
             std::pair{"chlkc_math.cpp", "TRISC_MATH"},
             std::pair{"chlkc_pack.cpp", "TRISC_PACK"},
         }) {
        WriteTextFile(
            JoinPath(kernel_dir, file),
            std::string{"#define "} + define + "\n#include \"defines_generated.h\"\nvoid kernel_main();\n" +
                "#include \"" + kernel_source + "\"\n");
    }
    for (const char* target : {"trisc0", "trisc1", "trisc2"}) {
        ASSERT_FALSE(llvm::sys::fs::create_directories(JoinPath(kernel_dir, target)));
    }
    const std::string pch_dir{JoinPath(capture_dir, "cache/pch/1f2e3d4c5b6a7980")};
    WriteTextFile(JoinPath(pch_dir, "pch.h"), ReadTextFile(JoinPath(metal_root, "tt_metal/hw/inc/internal/pch.h")));
    WriteTextFile(JoinPath(pch_dir, "pch.h.gch"), "not a clang precompiled header");

    std::string jit_log{ReadTextFile(JoinPath(fixture_dir, "jit.log.in"))};
    ReplaceAll(jit_log, "@TT_METAL_ROOT@", metal_root);
    ReplaceAll(jit_log, "@SFPI_ROOT@", sfpi_root);
    ReplaceAll(jit_log, "@CAPTURE@", capture_dir.str());
    const std::string jit_log_path{JoinPath(capture_dir, "jit.log")};
    WriteTextFile(jit_log_path, jit_log);

    CheckRegistry registry;
    std::optional<std::string> observed_kernel_file;
    ASSERT_FALSE(
        static_cast<bool>(registry.Register(
            std::make_unique<RecordingProvider>(
                [&](clang::ASTContext& ast, const CheckContext&, std::vector<Diagnostic>& out) -> llvm::Error {
                    observed_kernel_file = FindKernelMainFile(ast);
                    out.push_back(
                        Diagnostic{
                            "tt-exu-state",
                            {observed_kernel_file.value_or(""), 24, 5},
                            "synthetic check on real AST",
                            FindingConfidence::kDefinite,
                            {}});
                    return llvm::Error::success();
                }))));

    LintConfig config;
    config.jit_log = jit_log_path;
    config.role = ThreadRole::kMath;
    config.source_files = {"compute/add_compute.cpp"};
    config.format = OutputFormat::kJson;
    config.print_translation = true;
    config.quiet = true;

    std::string out_text;
    std::string err_text;
    llvm::raw_string_ostream out{out_text};
    llvm::raw_string_ostream err{err_text};

    const int exit_code{RunLinter(config, registry, out, err, source_dir)};
    EXPECT_EQ(exit_code, 0);
    ASSERT_TRUE(observed_kernel_file.has_value());
    EXPECT_TRUE(observed_kernel_file->ends_with("example_kernel/device/compute/add_compute.cpp"));

    EXPECT_NE(err_text.find("add_compute/8174652301937721 math"), std::string::npos);
    const llvm::json::Value parsed = llvm::cantFail(llvm::json::parse(out_text));
    const llvm::json::Object* root{parsed.getAsObject()};
    ASSERT_NE(root, nullptr);
    ASSERT_EQ(root->getArray("diagnostics")->size(), 1U);
    EXPECT_EQ(root->getObject("summary")->getInteger("analyzed"), 1);
    EXPECT_EQ(root->getObject("summary")->getInteger("skipped_commands"), 1);
}

#endif

}  // namespace
}  // namespace tt::lint
