#include "ttkl/check/dataflow_check.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "clang/Frontend/ASTUnit.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/check/check.hpp"
#include "ttkl/check/check_registry.hpp"
#include "ttkl/cli/config.hpp"
#include "ttkl/cli/runner.hpp"
#include "ttkl/compilation_ctx.hpp"
#include "ttkl/frontend.hpp"
#include "ttkl/sfpi_toolchain.hpp"

namespace tt::lint {
namespace {

constexpr std::string_view kApiHeader{"/virtual/tt_metal/hw/inc/api/compute/api.h"};
constexpr std::string_view kSdkHeader{"/virtual/tt_metal/hw/inc/internal/helper.h"};
constexpr std::string_view kKernelFile{"/virtual/kernels/kernel.cpp"};

constexpr std::string_view kApiSource{R"(#pragma once
namespace ckernel {
inline void compute_kernel_hw_startup(int = 0, int = 0, int = 0) {}
inline void add_init(int = 0, int = 0) {}
inline void add_tiles(int = 0, int = 0) {}
inline void tile_regs_acquire() {}
inline void tile_regs_commit() {}
inline void tile_regs_wait() {}
inline void tile_regs_release() {}
inline void pack_tile(int = 0, int = 0) {}
inline void reduce_init(int = 0, int = 0) {}
inline void reduce_uninit() {}
}  // namespace ckernel
using namespace ckernel;
volatile int flag = 0;
)"};

constexpr std::string_view kSdkHelperSource{R"(#pragma once
#include "/virtual/tt_metal/hw/inc/api/compute/api.h"
inline void sdk_add_wrapper() { add_tiles(); }
)"};

[[nodiscard]] std::vector<Diagnostic> RunDataflow(std::string_view body, ThreadRole role = ThreadRole::kMath) {
    const std::string code{
        "#include \"" + std::string{kApiHeader} + "\"\n#include \"" + std::string{kSdkHeader} + "\"\n" +
        std::string{body}};
    const std::array<FileOverlay, 3> overlays{{
        {std::string{kApiHeader}, std::string{kApiSource}},
        {std::string{kSdkHeader}, std::string{kSdkHelperSource}},
        {std::string{kKernelFile}, code},
    }};
    const CompileCommand command{
        "/", std::string{kKernelFile}, {"clang++", "-std=c++20", "-fsyntax-only", std::string{kKernelFile}}};
    llvm::Expected<std::unique_ptr<clang::ASTUnit>> ast{BuildAst(command, overlays)};
    EXPECT_TRUE(static_cast<bool>(ast)) << llvm::toString(ast.takeError());
    if (!ast || !*ast) {
        return {};
    }
    const Context compilation{KernelId{"test_kernel", "0", role}, command};
    const CheckContext ctx{compilation};
    const DataflowCheck check;
    std::vector<Diagnostic> diagnostics;
    llvm::Error err{check.Run((*ast)->getASTContext(), ctx, diagnostics)};
    EXPECT_FALSE(static_cast<bool>(err)) << llvm::toString(std::move(err));
    return diagnostics;
}

[[nodiscard]] bool HasNoteContaining(const Diagnostic& diag, std::string_view needle) {
    return std::any_of(diag.notes.begin(), diag.notes.end(), [needle](const DiagnosticNote& note) {
        return note.message.find(needle) != std::string::npos;
    });
}

TEST(DataflowCheckTest, CleanKernelProducesNoDiagnostics) {
    constexpr std::string_view kClean{R"(
void kernel_main() {
    compute_kernel_hw_startup();
    add_init();
    tile_regs_acquire();
    add_tiles();
    tile_regs_commit();
    tile_regs_wait();
    pack_tile();
    tile_regs_release();
}
)"};
    for (const ThreadRole role : {ThreadRole::kUnpack, ThreadRole::kMath, ThreadRole::kPack}) {
        EXPECT_TRUE(RunDataflow(kClean, role).empty());
    }
}

TEST(DataflowCheckTest, ReportsMissingInitWithOriginAndPossibleBranchWording) {
    const std::vector<Diagnostic> definite{RunDataflow(R"(
void kernel_main() {
    compute_kernel_hw_startup();
    tile_regs_acquire();
    add_tiles();
    tile_regs_commit();
}
)")};
    ASSERT_EQ(definite.size(), 1U);
    EXPECT_EQ(definite[0].check_name, "tt-exu-state");
    EXPECT_EQ(definite[0].confidence, FindingConfidence::kDefinite);
    EXPECT_EQ(definite[0].location.file, kKernelFile);
    EXPECT_NE(definite[0].message.find("'add_tiles' requires 'fpu'"), std::string::npos);
    EXPECT_NE(definite[0].message.find("is 'idle'"), std::string::npos);
    EXPECT_TRUE(HasNoteContaining(definite[0], "compute_kernel_hw_startup"));

    const std::vector<Diagnostic> possible{RunDataflow(R"(
void kernel_main() {
    compute_kernel_hw_startup();
    if (flag) { add_init(); }
    tile_regs_acquire();
    add_tiles();
    tile_regs_commit();
}
)")};
    ASSERT_EQ(possible.size(), 1U);
    EXPECT_EQ(possible[0].check_name, "tt-exu-state");
    EXPECT_EQ(possible[0].confidence, FindingConfidence::kPossible);
    EXPECT_NE(possible[0].message.find("may be 'idle'"), std::string::npos);
}

TEST(DataflowCheckTest, ReportsDstLifecycleWithAcquireHintAndKernelExitWithUninitHint) {
    const std::vector<Diagnostic> missing_acquire{RunDataflow(R"(
void kernel_main() {
    compute_kernel_hw_startup();
    add_init();
    add_tiles();
}
)")};
    ASSERT_EQ(missing_acquire.size(), 1U);
    EXPECT_EQ(missing_acquire[0].check_name, "tt-dst-lifecycle");
    EXPECT_NE(missing_acquire[0].message.find("'dst_math'"), std::string::npos);
    EXPECT_TRUE(HasNoteContaining(missing_acquire[0], "tile_regs_acquire"));

    const std::vector<Diagnostic> missing_uninit{RunDataflow(R"(
void kernel_main() {
    compute_kernel_hw_startup();
    reduce_init();
}
)")};
    ASSERT_EQ(missing_uninit.size(), 1U);
    EXPECT_EQ(missing_uninit[0].check_name, "tt-kernel-exit");
    EXPECT_NE(missing_uninit[0].message.find("when kernel returns"), std::string::npos);
    EXPECT_TRUE(HasNoteContaining(missing_uninit[0], "reduce_uninit"));
}

TEST(DataflowCheckTest, ReportsInitialStateStartupHintAndSdkImplementationSiteNote) {
    const std::vector<Diagnostic> missing_startup{RunDataflow(R"(
void kernel_main() {
    add_init();
}
)")};
    ASSERT_EQ(missing_startup.size(), 1U);
    EXPECT_EQ(missing_startup[0].check_name, "tt-exu-state");
    EXPECT_TRUE(HasNoteContaining(missing_startup[0], "compute_kernel_hw_startup"));

    const std::vector<Diagnostic> sdk_site{RunDataflow(R"(
void kernel_main() {
    compute_kernel_hw_startup();
    tile_regs_acquire();
    sdk_add_wrapper();
    tile_regs_commit();
}
)")};
    ASSERT_EQ(sdk_site.size(), 1U);
    EXPECT_EQ(sdk_site[0].location.file, kKernelFile);
    EXPECT_TRUE(HasNoteContaining(sdk_site[0], "inside the TT-Metal implementation"));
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

TEST(DataflowEndToEndTest, ChecksCleanAndMutatedWormholeAddComputeKernel) {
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
    ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("ttkl-dataflow-e2e", capture_dir));
    struct Cleanup {
        llvm::SmallString<256>& dir;
        ~Cleanup() {
            if (!dir.empty()) {
                EXPECT_FALSE(llvm::sys::fs::remove_directories(dir));
            }
        }
    } cleanup{capture_dir};

    const std::string kernel_dir{
        JoinPath(capture_dir, "cache/5032861097226391347/kernels/add_compute/8174652301937721")};
    const std::string fixture_dir{JoinPath(source_dir, "tests/fixtures/wormhole_add_compute")};
    const std::string original_kernel{
        ReadTextFile(JoinPath(source_dir, "example_kernel/device/compute/add_compute.cpp"))};
    const std::string kernel_copy{JoinPath(capture_dir, "add_compute.cpp")};
    WriteTextFile(kernel_copy, original_kernel);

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
                "#include \"" + kernel_copy + "\"\n");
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

    const CheckRegistry registry{CheckRegistry::CreateDefault()};

    {
        LintConfig config;
        config.jit_log = jit_log_path;
        std::string out_text;
        std::string err_text;
        llvm::raw_string_ostream out{out_text};
        llvm::raw_string_ostream err{err_text};
        EXPECT_EQ(RunLinter(config, registry, out, err, source_dir), 0) << err_text;
        EXPECT_TRUE(out_text.empty()) << out_text;
    }

    {
        std::string broken_init{original_kernel};
        ReplaceAll(broken_init, "add_init(cb_in0, cb_in1);", "");
        WriteTextFile(kernel_copy, broken_init);

        LintConfig config;
        config.jit_log = jit_log_path;
        config.warnings_as_errors = "*";
        std::string out_text;
        std::string err_text;
        llvm::raw_string_ostream out{out_text};
        llvm::raw_string_ostream err{err_text};
        EXPECT_EQ(RunLinter(config, registry, out, err, source_dir), 1);
        EXPECT_NE(out_text.find("[tt-exu-state]"), std::string::npos) << out_text;
        EXPECT_NE(out_text.find("add_compute/8174652301937721 math"), std::string::npos) << out_text;
        EXPECT_NE(out_text.find("add_compute/8174652301937721 unpack"), std::string::npos) << out_text;
    }

    {
        std::string broken_dst{original_kernel};
        ReplaceAll(broken_dst, "tile_regs_acquire();", "");
        WriteTextFile(kernel_copy, broken_dst);

        LintConfig config;
        config.jit_log = jit_log_path;
        config.checks = "tt-dst-lifecycle";
        std::string out_text;
        std::string err_text;
        llvm::raw_string_ostream out{out_text};
        llvm::raw_string_ostream err{err_text};
        EXPECT_EQ(RunLinter(config, registry, out, err, source_dir), 0);
        EXPECT_NE(out_text.find("[tt-dst-lifecycle]"), std::string::npos) << out_text;
        EXPECT_NE(
            out_text.find("contexts: add_compute/8174652301937721 math, add_compute/8174652301937721 unpack"),
            std::string::npos)
            << out_text;
    }
}

#endif

}  // namespace
}  // namespace tt::lint
