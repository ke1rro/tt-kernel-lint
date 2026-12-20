// Parses Wormhole compute kernels with the real SFPI 7.90.0 headers and the TT-Metal submodule.
//
// Needs TTKL_SFPI_ROOT pointing at an SFPI 7.90.0 installation (the directory holding compiler/ and include/); the
// tests are skipped otherwise. The capture is synthesized from tt_metal/jit_build/genfiles.cpp and build.cpp for the
// example add_compute kernel, so it checks the translator and the frontend, not a particular TT-Metal run.

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/ExprCXX.h"
#include "clang/ASTMatchers/ASTMatchFinder.h"
#include "clang/ASTMatchers/ASTMatchers.h"
#include "clang/Basic/Diagnostic.h"
#include "clang/Frontend/ASTUnit.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/ErrorOr.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/analysis/lowering_manager.hpp"
#include "ttkl/analysis/program.hpp"
#include "ttkl/check/checker.hpp"
#include "ttkl/compilation_ctx.hpp"
#include "ttkl/frontend.hpp"
#include "ttkl/jit_capture.hpp"
#include "ttkl/sfpi_toolchain.hpp"
#include "ttkl/target_profile.hpp"
#include "ttkl/translator.hpp"

namespace tt::lint {
namespace {

constexpr std::string_view kSourceDirectory{TTKL_SOURCE_DIR};
constexpr std::string_view kKernelDirectory{"cache/5032861097226391347/kernels/add_compute/8174652301937721"};
constexpr std::string_view kPchDirectory{"cache/pch/1f2e3d4c5b6a7980"};

std::string Join(llvm::StringRef base, llvm::StringRef first, llvm::StringRef second = {}) {
    llvm::SmallString<256> path{base};
    llvm::sys::path::append(path, first);
    if (!second.empty()) {
        llvm::sys::path::append(path, second);
    }
    return std::string{path};
}

std::string ReadFile(const std::string& path) {
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer{llvm::MemoryBuffer::getFile(path)};
    return buffer ? std::string{(*buffer)->getBuffer()} : std::string{};
}

void WriteFile(const std::string& path, std::string_view contents) {
    ASSERT_FALSE(llvm::sys::fs::create_directories(llvm::sys::path::parent_path(path)));
    std::error_code error;
    llvm::raw_fd_ostream stream{path, error};
    ASSERT_FALSE(error) << path << ": " << error.message();
    stream << contents;
}

void ReplaceAll(std::string& text, std::string_view from, std::string_view to) {
    for (std::size_t position{text.find(from)}; position != std::string::npos;
         position = text.find(from, position + to.size())) {
        text.replace(position, from.size(), to);
    }
}

// Collects error messages so that a failure shows what Clang rejected.
class ErrorCollector final : public clang::DiagnosticConsumer {
    std::vector<std::string> errors_;

public:
    void HandleDiagnostic(clang::DiagnosticsEngine::Level level, const clang::Diagnostic& info) override {
        DiagnosticConsumer::HandleDiagnostic(level, info);
        if (level >= clang::DiagnosticsEngine::Error) {
            llvm::SmallString<256> message;
            info.FormatDiagnostic(message);
            errors_.emplace_back(message);
        }
    }

    [[nodiscard]] const std::vector<std::string>& errors() const noexcept { return errors_; }
};

// Number of calls to `callee_name` in the template instantiations of `caller_name`, i.e. the code kernel_main uses.
std::size_t CountCalls(clang::ASTContext& context, std::string_view caller_name, std::string_view callee_name) {
    using namespace clang::ast_matchers;
    const auto calls{match(
        callExpr(
            callee(functionDecl(hasName(std::string{callee_name}))),
            hasAncestor(functionDecl(hasName(std::string{caller_name}), isTemplateInstantiation()))),
        context)};
    return calls.size();
}

// Whether `function` builds an sfpi::vInt with the one-parameter constructor whose parameter type names `parameter`.
bool ConstructsVIntFrom(clang::ASTContext& context, std::string_view function, std::string_view parameter) {
    using namespace clang::ast_matchers;
    const auto constructions{match(
        cxxConstructExpr(
            hasAncestor(functionDecl(hasName(std::string{function}))),
            hasDeclaration(cxxConstructorDecl(ofClass(hasName("::sfpi::vInt")), parameterCountIs(1)).bind("ctor"))),
        context)};
    return std::any_of(constructions.begin(), constructions.end(), [parameter](const BoundNodes& nodes) {
        const auto* constructor{nodes.getNodeAs<clang::CXXConstructorDecl>("ctor")};
        return constructor->getParamDecl(0)->getType().getAsString().find(parameter) != std::string::npos;
    });
}

struct KernelTrace {
    const KernelAnalysis& analysis;
    const FactSpace& space;
    ThreadRole role;

    const SiteState* Site(std::string_view operation) const {
        const auto& sites{analysis.solution.sites};
        const auto match{
            [&](const SiteState& site) { return analysis.program.events.at(site.key.event).name == operation; }};
        EXPECT_EQ(std::ranges::count_if(sites, match), 1) << operation;
        const auto found{std::ranges::find_if(sites, match)};
        return found == sites.end() ? nullptr : &*found;
    }

    std::set<std::string_view> States(const FactSet& facts, AttributeId attribute) const {
        std::set<std::string_view> names;
        for (const StateId state : space.States(facts, attribute)) {
            names.insert(space.state_name(attribute, state));
        }
        return names;
    }

    void Expect(
        std::string_view operation, std::string_view attribute, const std::set<std::string_view>& expected) const {
        SCOPED_TRACE(std::string{operation} + " " + std::string{attribute});
        for (std::size_t index{0}; index < space.attribute_count(); ++index) {
            const auto id{static_cast<AttributeId>(index)};
            if (space.attribute_name(id) != attribute) {
                continue;
            }
            if (operation == "exit") {
                ASSERT_TRUE(analysis.solution.exit_facts);
                EXPECT_EQ(States(*analysis.solution.exit_facts, id), expected);
                return;
            }
            const auto* site{Site(operation)};
            ASSERT_NE(site, nullptr);
            EXPECT_EQ(States(site->facts, id), expected);
            return;
        }
        FAIL() << attribute;
    }

    void Violation(
        std::string_view operation,
        std::string_view attribute,
        Severity severity,
        const std::set<std::string_view>& active,
        std::string_view rejected,
        std::string_view origin) const {
        Expect(operation, attribute, active);
        ASSERT_EQ(analysis.solution.findings.size(), 1U);
        const auto& finding{analysis.solution.findings.front()};
        EXPECT_EQ(space.attribute_name(finding.attribute), attribute);
        EXPECT_EQ(finding.severity, severity);
        EXPECT_EQ(States(finding.active_states, finding.attribute), active);
        EXPECT_EQ(States(finding.rejected_states, finding.attribute), std::set<std::string_view>{rejected});
        EXPECT_FALSE(finding.from_initial_state);
        ASSERT_EQ(finding.sites.size(), 1U);
        if (operation == "exit") {
            EXPECT_EQ(finding.event, kKernelExit);
        } else {
            const auto* site{Site(operation)};
            ASSERT_NE(site, nullptr);
            EXPECT_EQ(finding.sites.front(), site->key);
        }
        const auto* cause{Site(origin)};
        ASSERT_NE(cause, nullptr);
        EXPECT_EQ(finding.origins, std::vector<AnchorId>{cause->key.site});
    }
};

class WormholeIntegrationTest : public ::testing::Test {
protected:
    std::string sfpi_root_;
    std::string metal_root_;
    llvm::SmallString<256> capture_;

    void SetUp() override {
        const char* sfpi_root{std::getenv("TTKL_SFPI_ROOT")};
        if (sfpi_root == nullptr || *sfpi_root == '\0') {
            GTEST_SKIP() << "set TTKL_SFPI_ROOT to an SFPI 7.90.0 installation";
        }
        sfpi_root_ = sfpi_root;
        metal_root_ = Join(kSourceDirectory, "tt-metal");
        if (!llvm::sys::fs::exists(Join(metal_root_, "tt_metal/hw/firmware/src/tt-1xx/trisck.cc"))) {
            GTEST_SKIP() << "the tt-metal submodule is not checked out";
        }
        ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("ttkl-wormhole", capture_));
    }

    void TearDown() override {
        if (!capture_.empty()) {
            EXPECT_FALSE(llvm::sys::fs::remove_directories(capture_));
        }
    }

    [[nodiscard]] std::string Fixture(llvm::StringRef file) const {
        return Join(kSourceDirectory, "tests/fixtures/wormhole_add_compute", file);
    }

    // The files genfiles.cpp writes for a compute kernel, and the log build.cpp writes for its compiles.
    std::string WriteCapture(const std::string& kernel_source) {
        const std::string kernel_directory{Join(capture_, kKernelDirectory)};
        WriteFile(Join(kernel_directory, "defines_generated.h"), "#pragma once\n");
        WriteFile(Join(kernel_directory, "chlkc_descriptors.h"), ReadFile(Fixture("chlkc_descriptors.h")));
        for (const auto& [file, define] : {
                 std::pair{"chlkc_unpack.cpp", "TRISC_UNPACK"},
                 std::pair{"chlkc_math.cpp", "TRISC_MATH"},
                 std::pair{"chlkc_pack.cpp", "TRISC_PACK"},
             }) {
            WriteFile(
                Join(kernel_directory, file),
                std::string{"#define "} + define + "\n#include \"defines_generated.h\"\nvoid kernel_main();\n" +
                    "#include \"" + kernel_source + "\"\n");
        }
        for (const char* target : {"trisc0", "trisc1", "trisc2"}) {
            EXPECT_FALSE(llvm::sys::fs::create_directories(Join(kernel_directory, target)));
        }
        const std::string pch_directory{Join(capture_, kPchDirectory)};
        WriteFile(Join(pch_directory, "pch.h"), ReadFile(Join(metal_root_, "tt_metal/hw/inc/internal/pch.h")));
        WriteFile(Join(pch_directory, "pch.h.gch"), "not a clang precompiled header");

        std::string log{ReadFile(Fixture("jit.log.in"))};
        ReplaceAll(log, "@TT_METAL_ROOT@", metal_root_);
        ReplaceAll(log, "@SFPI_ROOT@", sfpi_root_);
        ReplaceAll(log, "@CAPTURE@", capture_.str());
        return log;
    }

    void CheckKernel(std::string_view source, std::string_view variant, const auto& verify) {
        SCOPED_TRACE(std::string{variant});
        const std::string path{Join(capture_, "kernel.cpp")};
        WriteFile(path, "#define " + std::string{variant} + R"(
#include "api/compute/common.h"
#include "api/compute/compute_kernel_api.h"
)" + std::string{source});
        const auto commands{llvm::cantFail(ParseJitBuildLog(WriteCapture(path)))};
        ASSERT_FALSE(commands.empty());
        const auto toolchain{OpenToolchain(llvm::cantFail(FindSfpiCompiler(commands.front())))};
        ASSERT_TRUE(toolchain);
        LoweringManager lowering;
        std::set<ThreadRole> roles;
        for (const auto& command : commands) {
            const auto context{llvm::cantFail(IdentifyComputeContext(command))};
            if (!context) {
                continue;
            }
            const auto role{context->kernel().role};
            SCOPED_TRACE(std::string{ThreadRoleName(role)});
            ASSERT_TRUE(roles.insert(role).second);
            const auto translation{llvm::cantFail(TranslateSfpiCommand(*context, *toolchain))};
            ErrorCollector diagnostics;
            auto ast{BuildAst(translation.command, toolchain->overlays(), &diagnostics)};
            ASSERT_EQ(diagnostics.errors(), std::vector<std::string>{});
            ASSERT_TRUE(ast) << llvm::toString(ast.takeError());
            const auto& schema{llvm::cantFail(lowering.SchemaFor(role))};
            auto analysis{AnalyzeKernel((*ast)->getASTContext(), schema)};
            ASSERT_TRUE(analysis) << llvm::toString(analysis.takeError());
            verify(KernelTrace{*analysis, schema.space(), role});
            if (::testing::Test::HasFailure()) {
                ReportFindings(llvm::errs(), *analysis, schema.space(), context->kernel());
            }
        }
        EXPECT_EQ(roles.size(), 3U);
    }

    [[nodiscard]] static std::optional<SfpiToolchain> OpenToolchain(std::string_view compiler) {
        llvm::Expected<SfpiToolchain> toolchain{
            SfpiToolchain::OpenForCompiler(compiler, WormholeSfpiProfile(), *llvm::vfs::getRealFileSystem())};
        if (!toolchain) {
            ADD_FAILURE() << llvm::toString(toolchain.takeError());
            return std::nullopt;
        }
        return std::move(*toolchain);
    }
};

TEST_F(WormholeIntegrationTest, ParsesEveryComputeRoleOfACapture) {
    const std::vector<CompileCommand> commands{llvm::cantFail(
        ParseJitBuildLog(WriteCapture(Join(kSourceDirectory, "example_kernel/device/compute/add_compute.cpp"))))};
    ASSERT_EQ(commands.size(), 4U) << "unpack, math, pack and one data movement compile";

    std::vector<Context> contexts;
    for (const CompileCommand& command : commands) {
        if (std::optional<Context> context{llvm::cantFail(IdentifyComputeContext(command))}) {
            contexts.push_back(std::move(*context));
        }
    }
    ASSERT_EQ(contexts.size(), 3U);
    const std::optional<SfpiToolchain> toolchain{
        OpenToolchain(llvm::cantFail(FindSfpiCompiler(contexts.front().command())))};
    ASSERT_TRUE(toolchain.has_value());
    EXPECT_EQ(toolchain->overlays().size(), 2U);

    LoweringManager lowering;
    for (const Context& context : contexts) {
        const std::string_view role{ThreadRoleName(context.kernel().role)};
        SCOPED_TRACE(std::string{role});
        EXPECT_EQ(context.kernel().name, "add_compute");
        EXPECT_EQ(context.kernel().variant, "8174652301937721");

        const TranslationResult translation{llvm::cantFail(TranslateSfpiCommand(context, *toolchain))};
        ErrorCollector diagnostics;
        llvm::Expected<std::unique_ptr<clang::ASTUnit>> ast{
            BuildAst(translation.command, toolchain->overlays(), &diagnostics)};
        ASSERT_TRUE(static_cast<bool>(ast)) << llvm::toString(ast.takeError());
        EXPECT_EQ(diagnostics.errors(), std::vector<std::string>{});

        clang::ASTContext& ast_context{(*ast)->getASTContext()};
        const auto& schema{llvm::cantFail(lowering.SchemaFor(context.kernel().role))};
        auto analysis{AnalyzeKernel(ast_context, schema)};
        ASSERT_TRUE(static_cast<bool>(analysis)) << llvm::toString(analysis.takeError());
        EXPECT_TRUE(analysis->solution.findings.empty());
        EXPECT_EQ(
            std::ranges::any_of(
                analysis->program.events, [](const EventSemantics& event) { return event.name == "add_tiles"; }),
            context.kernel().role != ThreadRole::kPack);

        const std::size_t unpack_calls{CountCalls(ast_context, "add_tiles", "llk_unpack_AB")};
        const std::size_t math_calls{CountCalls(ast_context, "add_tiles", "llk_math_eltwise_binary")};
        switch (context.kernel().role) {
            case ThreadRole::kUnpack:
                EXPECT_EQ(unpack_calls, 1U);
                EXPECT_EQ(math_calls, 0U);
                break;
            case ThreadRole::kMath:
                EXPECT_EQ(unpack_calls, 0U);
                EXPECT_EQ(math_calls, 1U);
                break;
            case ThreadRole::kPack:
                EXPECT_EQ(unpack_calls, 0U);
                EXPECT_EQ(math_calls, 0U);
                break;
        }
    }
}

TEST_F(WormholeIntegrationTest, ReductionCleanupControlsMatmulAndPackExit) {
    for (const std::string_view variant : {"CLEAN", "SKIP_RESET", "EARLY_RETURN", "LEAK_ACC"}) {
        CheckKernel(
            R"(
#include "api/compute/reduce.h"
#include "api/compute/matmul.h"

void finish_reduction() {
#ifdef EARLY_RETURN
    if (get_arg_val<uint32_t>(0)) {
        return;
    }
#endif
#ifndef SKIP_RESET
    reduce_uninit(0);
#endif
}

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    enable_fp32_dest_acc();
    reduce_init<PoolType::SUM, ReduceDim::REDUCE_ROW>(0, 1, 16);
    tile_regs_acquire();
    reduce_tile<PoolType::SUM, ReduceDim::REDUCE_ROW>(0, 1, 0, 0, 0);
    tile_regs_commit();
    tile_regs_wait();
    pack_tile(0, 16);
    tile_regs_release();
    finish_reduction();
#ifndef LEAK_ACC
    disable_fp32_dest_acc();
#endif
    matmul_block_init(0, 1);
    tile_regs_acquire();
    matmul_tiles(0, 1, 0, 0, 0);
    tile_regs_commit();
    tile_regs_wait();
    tile_regs_release();
}
)",
            variant,
            [&](const KernelTrace& trace) {
                const bool pack{trace.role == ThreadRole::kPack};
                const auto unit{trace.role == ThreadRole::kMath ? "fpu" : ThreadRoleName(trace.role)};
                const auto* dirty{pack ? "reduce_mask [dirty]" : "reduce [dirty]"};
                const auto* op{pack ? "pack_tile" : "reduce_tile"};
                trace.Expect(op, unit, {dirty});
                trace.Expect(op, pack ? "dst_pack" : "dst_math", {"held"});
                trace.Expect(op, "dest_acc", {"overridden"});
                trace.Expect("exit", "dest_acc", {variant == "LEAK_ACC" ? "overridden" : "default"});
                const auto* target{pack ? "exit" : "matmul_block_init"};
                if (!pack) {
                    trace.Expect("matmul_tiles", unit, {"matmul_block"});
                }
                if (variant == "SKIP_RESET") {
                    trace.Violation(target, unit, Severity::kDefinite, {dirty}, dirty, "reduce_init");
                } else if (variant == "EARLY_RETURN") {
                    trace.Violation(target, unit, Severity::kPossible, {"idle", dirty}, dirty, "reduce_init");
                } else {
                    trace.Expect(target, unit, {"idle"});
                    if (variant == "LEAK_ACC") {
                        trace.Violation(
                            "exit",
                            "dest_acc",
                            Severity::kDefinite,
                            {"overridden"},
                            "overridden",
                            "enable_fp32_dest_acc");
                    } else {
                        EXPECT_TRUE(trace.analysis.solution.findings.empty());
                    }
                }
            });
    }
}

TEST_F(WormholeIntegrationTest, ScalarReductionDirtiesPackOnlyAtTheOperation) {
    for (const std::string_view variant : {"CLEAN", "LEAK_MASK"}) {
        CheckKernel(
            R"(
#include "api/compute/experimental/mul_reduce_scalar.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    mul_reduce_scalar_init(0, 1);
    tile_regs_acquire();
    mul_reduce_scalar_tile(0, 1, 16, 1);
    tile_regs_commit();
    tile_regs_wait();
    pack_tile(0, 16);
    tile_regs_release();
#ifndef LEAK_MASK
    mul_reduce_scalar_uninit();
#endif
}
)",
            variant,
            [&](const KernelTrace& trace) {
                if (trace.role == ThreadRole::kPack) {
                    trace.Expect("mul_reduce_scalar_tile", "pack", {"idle"});
                    trace.Expect("pack_tile", "pack", {"mul_reduce_scalar_mask [dirty]"});
                    trace.Expect("exit", "dst_pack", {"free"});
                    if (variant == "LEAK_MASK") {
                        trace.Violation(
                            "exit",
                            "pack",
                            Severity::kDefinite,
                            {"mul_reduce_scalar_mask [dirty]"},
                            "mul_reduce_scalar_mask [dirty]",
                            "mul_reduce_scalar_tile");
                        return;
                    }
                    trace.Expect("exit", "pack", {"idle"});
                } else {
                    trace.Expect(
                        "mul_reduce_scalar_tile",
                        trace.role == ThreadRole::kMath ? "fpu" : "unpack",
                        {"mul_reduce_scalar"});
                    trace.Expect("mul_reduce_scalar_tile", "dst_math", {"held"});
                }
                EXPECT_TRUE(trace.analysis.solution.findings.empty());
            });
    }
}

TEST_F(WormholeIntegrationTest, PoolingHasIndependentUnpackAndPackCleanup) {
    for (const std::string_view variant : {"CLEAN", "KEEP_UNPACK", "KEEP_PACK"}) {
        CheckKernel(
            R"(
#define REDUCE_OP PoolType::MAX
#define REDUCE_DIM ReduceDim::REDUCE_COL
#include "api/compute/pack_untilize.h"
#include "api/compute/reduce.h"
#include "api/compute/tilize.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    tilizeA_B_reduce_init(0, 1, 1);
    pack_untilize_dest_init<1>(16);
    tile_regs_acquire();
    unpack_tilizeA_B_block(0, 1, 1, 0);
    reduce_tile_math<REDUCE_OP, REDUCE_DIM>(0);
    tile_regs_commit();
    tile_regs_wait();
    pack_untilize_dest<1>(16);
    tile_regs_release();
#ifndef KEEP_UNPACK
    unpack_tilizeA_B_uninit(0);
#endif
#ifndef KEEP_PACK
    pack_untilize_uninit(16);
#endif
}
)",
            variant,
            [&](const KernelTrace& trace) {
                if (trace.role == ThreadRole::kMath) {
                    trace.Expect("reduce_tile_math", "fpu", {"tilize_ab_reduce"});
                    trace.Expect("reduce_tile_math", "dst_math", {"held"});
                    trace.Expect("exit", "fpu", {"tilize_ab_reduce"});
                } else {
                    const bool pack{trace.role == ThreadRole::kPack};
                    const auto* unit{pack ? "pack" : "unpack"};
                    const auto* dirty{pack ? "pack_untilize [dirty]" : "tilize_ab [dirty]"};
                    const auto* op{pack ? "pack_untilize_dest" : "unpack_tilizeA_B_block"};
                    trace.Expect(op, unit, {dirty});
                    trace.Expect(op, pack ? "dst_pack" : "dst_math", {"held"});
                    if (variant == (pack ? "KEEP_PACK" : "KEEP_UNPACK")) {
                        trace.Violation(
                            "exit",
                            unit,
                            Severity::kDefinite,
                            {dirty},
                            dirty,
                            pack ? "pack_untilize_dest_init" : "tilizeA_B_reduce_init");
                        return;
                    }
                    trace.Expect("exit", unit, {"idle"});
                }
                EXPECT_TRUE(trace.analysis.solution.findings.empty());
            });
    }
}

TEST_F(WormholeIntegrationTest, NestedMatmulPreservesIndependentActivations) {
    for (const std::string_view variant : {"CLEAN", "NO_REINIT", "CLOBBER_MATH", "NO_PACK_INIT"}) {
        CheckKernel(
            R"(
#include "api/compute/matmul.h"
#include "api/compute/eltwise_unary/gelu.h"
#include "api/compute/eltwise_unary/relu.h"

void kernel_main() {
    compute_kernel_hw_startup(0, 1, 16);
    gelu_tile_init();
#ifndef NO_PACK_INIT
    gelu_tile_init_pack();
#endif
    matmul_block_init(0, 1);
    for (uint32_t row = 0; row < get_arg_val<uint32_t>(0); ++row) {
        for (uint32_t col = 0; col < get_arg_val<uint32_t>(1); ++col) {
            tile_regs_acquire();
            matmul_block(0, 1, 0, 0, 0, 0, 1, 1, 1);
#ifdef CLOBBER_MATH
            relu_tile_init();
#endif
            gelu_tile(0);
            tile_regs_commit();
            tile_regs_wait();
            gelu_tile_pack(0);
            pack_tile(0, 16);
            tile_regs_release();
        }
        matmul_init(0, 1);
#ifndef NO_REINIT
        matmul_block_init(0, 1);
#endif
    }
}
)",
            variant,
            [&](const KernelTrace& trace) {
                if (trace.role == ThreadRole::kPack) {
                    trace.Expect("gelu_tile_pack", "dst_pack", {"held"});
                    trace.Expect("pack_tile", "pack", {"idle"});
                    if (variant == "NO_PACK_INIT") {
                        trace.Violation(
                            "gelu_tile_pack",
                            "sfpu_pack",
                            Severity::kDefinite,
                            {"idle"},
                            "idle",
                            "compute_kernel_hw_startup");
                        return;
                    }
                    trace.Expect("gelu_tile_pack", "sfpu_pack", {"gelu_tile_pack"});
                } else {
                    const auto* unit{trace.role == ThreadRole::kMath ? "fpu" : "unpack"};
                    trace.Expect("matmul_block", "dst_math", {"held"});
                    if (variant == "NO_REINIT") {
                        trace.Violation(
                            "matmul_block",
                            unit,
                            Severity::kPossible,
                            {"matmul_block", "matmul"},
                            "matmul",
                            "matmul_init");
                        return;
                    }
                    trace.Expect("matmul_block", unit, {"matmul_block"});
                    if (trace.role == ThreadRole::kMath) {
                        trace.Expect("gelu_tile", "fpu", {"matmul_block"});
                        if (variant == "CLOBBER_MATH") {
                            trace.Violation(
                                "gelu_tile", "sfpu", Severity::kDefinite, {"relu_tile"}, "relu_tile", "relu_tile_init");
                            return;
                        }
                        trace.Expect("gelu_tile", "sfpu", {"gelu_tile"});
                    }
                }
                EXPECT_TRUE(trace.analysis.solution.findings.empty());
            });
    }
}

// Probes the properties that SFPI GCC fixes and Clang would otherwise get wrong: the newlib ilp32 type model and the
// vMag to vInt conversion that SFPI GCC resolves to the vInt(vMag) constructor.
TEST_F(WormholeIntegrationTest, MatchesSfpiGccTypeModelAndConversions) {
    const std::string probe{Join(capture_, "probe.cpp")};
    WriteFile(probe, R"(#include <climits>
#include <cstddef>
#include <cstdint>
#include <type_traits>
namespace ckernel { extern volatile std::uint32_t* instrn_buffer; }
#include <sfpi.h>

static_assert(sizeof(long) == 4 && sizeof(void*) == 4 && sizeof(long long) == 8);
static_assert(std::is_same_v<std::int32_t, long> && std::is_same_v<std::uint32_t, unsigned long>);
static_assert(std::is_same_v<std::int_least32_t, long> && std::is_same_v<std::uint_least32_t, unsigned long>);
static_assert(std::is_same_v<decltype(INT32_MAX), std::int32_t> && std::is_same_v<decltype(UINT32_MAX), std::uint32_t>);
static_assert(std::is_same_v<decltype(INT32_C(1)), std::int32_t> && std::is_same_v<decltype(UINT32_C(1)), std::uint32_t>);
static_assert(std::is_same_v<std::int_fast8_t, int> && std::is_same_v<std::int_fast16_t, int>);
static_assert(std::is_same_v<std::uint_fast8_t, unsigned> && std::is_same_v<std::uint_fast16_t, unsigned>);
static_assert(INT_FAST8_MAX == 0x7fffffff && UINT_FAST16_MAX == 0xffffffffU);
static_assert(std::is_same_v<std::size_t, unsigned> && std::is_same_v<std::intptr_t, int>);
static_assert(!std::is_signed_v<char> && __riscv_xlen == 32 && __riscv_xtttensixwh == 1);
static_assert(std::is_same_v<std::int_fast32_t, int> && std::is_same_v<std::uint_fast32_t, unsigned>);
static_assert(__cplusplus == 202002L, "SFPI GCC keeps 201703L, a known difference");

sfpi::vInt FromMagnitude(sfpi::vMag magnitude) { return magnitude; }
sfpi::vInt FromUInt16(sfpi::vUInt16 value) { return value; }
sfpi::vInt FromUInt8(sfpi::vUInt8 value) { return value; }
)");
    const std::string compiler{Join(sfpi_root_, "compiler/bin/riscv-tt-elf-g++")};
    const Context context{
        KernelId{"probe", "0", ThreadRole::kMath},
        CompileCommand{
            std::string{capture_},
            probe,
            {compiler,
             "-O3",
             "-std=c++17",
             "-ftt-nttp",
             "-mcpu=tt-wh-tensix",
             "-I" + Join(sfpi_root_, "include"),
             "-DARCH_WORMHOLE",
             "-DCOMPILE_FOR_TRISC=1",
             "-c",
             "-o",
             Join(capture_, "probe.o"),
             probe}}};
    const std::optional<SfpiToolchain> toolchain{OpenToolchain(compiler)};
    ASSERT_TRUE(toolchain.has_value());

    const TranslationResult translation{llvm::cantFail(TranslateSfpiCommand(context, *toolchain))};
    ErrorCollector diagnostics;
    llvm::Expected<std::unique_ptr<clang::ASTUnit>> ast{
        BuildAst(translation.command, toolchain->overlays(), &diagnostics)};
    ASSERT_TRUE(static_cast<bool>(ast)) << llvm::toString(ast.takeError());
    EXPECT_EQ(diagnostics.errors(), std::vector<std::string>{});

    // Overload ranking prefers the constructor taking the closest base: vUInt8 derives from vUInt16.
    clang::ASTContext& ast_context{(*ast)->getASTContext()};
    EXPECT_TRUE(ConstructsVIntFrom(ast_context, "FromMagnitude", "vMag"));
    EXPECT_TRUE(ConstructsVIntFrom(ast_context, "FromUInt16", "vUInt16"));
    EXPECT_TRUE(ConstructsVIntFrom(ast_context, "FromUInt8", "vUInt16"));
}

}  // namespace
}  // namespace tt::lint
