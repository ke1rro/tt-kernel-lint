#include "ttkl/capture.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/compilation_ctx.hpp"
#include "ttkl/source_position.hpp"

namespace tt::lint {
namespace {

constexpr std::string_view kCompiler{"/opt/tenstorrent/sfpi/compiler/bin/riscv-tt-elf-g++"};
constexpr std::string_view kSource{"/repo/tt_metal/hw/firmware/src/tt-1xx/trisck.cc"};

// The shape of the lines jit_build/build.cpp logs for one compute kernel compile.
std::string ComputeLine(std::string_view role_define, int trisc, std::string_view full_name) {
    const std::string object{
        "/cache/kernels/" + std::string{full_name} + "trisc" + std::to_string(trisc) + "/trisck.o"};
    return "2026-11-18 12:00:00.000 | info | BuildKernels | g++ compile cmd: " + std::string{kCompiler} +
           " -mcpu=tt-wh-tensix -D" + std::string{role_define} + " -DCOMPILE_FOR_TRISC=" + std::to_string(trisc) +
           R"( -DKERNEL_BUILD -DFULL_KERNEL_NAME=")" + std::string{full_name} + "\" -c -o " + object + " " +
           std::string{kSource} + " (build.cpp:877)\n";
}

std::string DataMovementLine() {
    return "2026-11-18 12:00:00.000 | info | BuildKernels | g++ compile cmd: " + std::string{kCompiler} +
           " -mcpu=tt-wh -DCOMPILE_FOR_BRISC -DKERNEL_BUILD -c -o /cache/kernels/reader/1/brisc/brisck.o "
           "/repo/tt_metal/hw/firmware/src/tt-1xx/brisck.cc (build.cpp:877)\n";
}

// A log file that lives for the duration of one test.
class TemporaryLog {
    llvm::SmallString<128> path_;

public:
    explicit TemporaryLog(std::string_view contents) {
        int descriptor{-1};
        EXPECT_FALSE(llvm::sys::fs::createTemporaryFile("ttkl-capture", "log", descriptor, path_));
        llvm::raw_fd_ostream stream{descriptor, /*shouldClose=*/true};
        stream << contents;
    }

    TemporaryLog(const TemporaryLog&) = delete;
    TemporaryLog(TemporaryLog&&) = delete;
    TemporaryLog& operator=(const TemporaryLog&) = delete;
    TemporaryLog& operator=(TemporaryLog&&) = delete;
    ~TemporaryLog() {
        if (const std::error_code error{llvm::sys::fs::remove(path_)}) {
            ADD_FAILURE() << path_.str().str() << ": " << error.message();
        }
    }

    [[nodiscard]] llvm::StringRef path() const noexcept { return path_; }
};

TEST(CaptureTest, MatchesKernelNameVariantAndRole) {
    const KernelId kernel{"add_compute", "42", ThreadRole::kMath};

    EXPECT_TRUE(MatchesCaptureFilter(kernel, {}));
    EXPECT_TRUE(MatchesCaptureFilter(kernel, {"add_compute", std::nullopt}));
    EXPECT_TRUE(MatchesCaptureFilter(kernel, {"add_compute/42", ThreadRole::kMath}));
    EXPECT_TRUE(MatchesCaptureFilter(kernel, {"add_compute/42/", std::nullopt}));
    EXPECT_FALSE(MatchesCaptureFilter(kernel, {"add_compute/7", std::nullopt}));
    EXPECT_FALSE(MatchesCaptureFilter(kernel, {"add", std::nullopt}));
    EXPECT_FALSE(MatchesCaptureFilter(kernel, {"", ThreadRole::kPack}));
}

TEST(CaptureTest, ReadsFilteredComputeContexts) {
    const TemporaryLog log{
        ComputeLine("UCK_CHLKC_MATH", 1, "add_compute/42/") + ComputeLine("UCK_CHLKC_PACK", 2, "add_compute/42/") +
        ComputeLine("UCK_CHLKC_MATH", 1, "mul_compute/7/") + DataMovementLine()};

    const std::vector<Context> all{llvm::cantFail(ReadCaptureLog(log.path(), {}))};
    ASSERT_EQ(all.size(), 3U);

    const std::vector<Context> math{llvm::cantFail(ReadCaptureLog(log.path(), {"add_compute", ThreadRole::kMath}))};
    ASSERT_EQ(math.size(), 1U);
    EXPECT_EQ(math.front().kernel().name, "add_compute");
    EXPECT_EQ(math.front().kernel().variant, "42");
    EXPECT_EQ(math.front().kernel().role, ThreadRole::kMath);
    EXPECT_EQ(math.front().command().directory, "/cache/kernels/add_compute/42/trisc1");
}

TEST(CaptureTest, ReportsUnreadableLogsAndInconsistentCommands) {
    llvm::Expected<std::vector<Context>> missing{ReadCaptureLog("/nonexistent/jit.log", {})};
    ASSERT_FALSE(static_cast<bool>(missing));
    EXPECT_NE(llvm::toString(missing.takeError()).find("cannot open capture log"), std::string::npos);

    const TemporaryLog inconsistent{ComputeLine("UCK_CHLKC_PACK", 1, "add_compute/42/")};
    llvm::Expected<std::vector<Context>> contexts{ReadCaptureLog(inconsistent.path(), {})};
    ASSERT_FALSE(static_cast<bool>(contexts));
    EXPECT_NE(llvm::toString(contexts.takeError()).find("COMPILE_FOR_TRISC=1"), std::string::npos);
}

class TemporaryDirectory {
    llvm::SmallString<128> path_;

public:
    TemporaryDirectory() { EXPECT_FALSE(llvm::sys::fs::createUniqueDirectory("ttkl-capture-dir", path_)); }

    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory(TemporaryDirectory&&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(TemporaryDirectory&&) = delete;
    ~TemporaryDirectory() {
        if (!path_.empty()) {
            if (const std::error_code error{llvm::sys::fs::remove_directories(path_)}) {
                ADD_FAILURE() << path_.str().str() << ": " << error.message();
            }
        }
    }

    [[nodiscard]] llvm::StringRef path() const noexcept { return path_; }

    [[nodiscard]] std::string WriteFile(llvm::StringRef relative_name, std::string_view contents) const {
        llvm::SmallString<256> full_path{path_};
        llvm::sys::path::append(full_path, relative_name);
        std::error_code error;
        llvm::raw_fd_ostream stream{full_path, error};
        EXPECT_FALSE(error) << full_path.str().str() << ": " << error.message();
        stream << contents;
        return std::string{full_path};
    }
};

std::string CompileCommandsJson() {
    return R"([
  {
    "directory": "/cache/kernels/add_compute/42/trisc1",
    "file": "/repo/tt_metal/hw/firmware/src/tt-1xx/trisck.cc",
    "arguments": [
      "/opt/tenstorrent/sfpi/compiler/bin/riscv-tt-elf-g++",
      "-mcpu=tt-wh-tensix",
      "-DUCK_CHLKC_MATH",
      "-DCOMPILE_FOR_TRISC=1",
      "-DKERNEL_BUILD",
      "-DFULL_KERNEL_NAME=\"add_compute/42/\"",
      "-c",
      "-o",
      "/cache/kernels/add_compute/42/trisc1/trisck.o",
      "/repo/tt_metal/hw/firmware/src/tt-1xx/trisck.cc"
    ]
  },
  {
    "directory": "/cache/kernels/reader/1/brisc",
    "file": "/repo/tt_metal/hw/firmware/src/tt-1xx/brisck.cc",
    "arguments": [
      "/opt/tenstorrent/sfpi/compiler/bin/riscv-tt-elf-g++",
      "-mcpu=tt-wh",
      "-DCOMPILE_FOR_BRISC",
      "-DKERNEL_BUILD",
      "-c",
      "-o",
      "/cache/kernels/reader/1/brisc/brisck.o",
      "/repo/tt_metal/hw/firmware/src/tt-1xx/brisck.cc"
    ]
  }
])";
}

TEST(CaptureTest, ReadsCompileCommandsFromFileAndDirectory) {
    const TemporaryDirectory directory;
    const std::string json_path{directory.WriteFile("compile_commands.json", CompileCommandsJson())};

    const std::vector<CompileCommand> from_file{llvm::cantFail(ReadCompileCommands(json_path))};
    ASSERT_EQ(from_file.size(), 2U);
    EXPECT_EQ(from_file.front().directory, "/cache/kernels/add_compute/42/trisc1");
    EXPECT_EQ(from_file.front().source_file, kSource);

    const std::vector<CompileCommand> from_dir{llvm::cantFail(ReadCompileCommands(directory.path()))};
    ASSERT_EQ(from_dir.size(), 2U);

    const CaptureResult loaded{llvm::cantFail(LoadCapture(CaptureFormat::kCompileCommands, directory.path(), {}))};
    ASSERT_EQ(loaded.contexts.size(), 1U);
    EXPECT_EQ(loaded.skipped, 1U);
    EXPECT_TRUE(loaded.errors.empty());
    EXPECT_EQ(loaded.contexts.front().kernel().name, "add_compute");
    EXPECT_EQ(loaded.contexts.front().kernel().variant, "42");
    EXPECT_EQ(loaded.contexts.front().kernel().role, ThreadRole::kMath);
}

TEST(CaptureTest, ReportsErrorsForMissingOrMalformedCompileCommands) {
    const TemporaryDirectory empty_dir;
    llvm::Expected<std::vector<CompileCommand>> missing_in_dir{ReadCompileCommands(empty_dir.path())};
    ASSERT_FALSE(static_cast<bool>(missing_in_dir));
    EXPECT_NE(llvm::toString(missing_in_dir.takeError()).find("compile_commands.json"), std::string::npos);

    const std::string bad_json{empty_dir.WriteFile("bad.json", "{not valid json")};
    llvm::Expected<std::vector<CompileCommand>> malformed{ReadCompileCommands(bad_json)};
    ASSERT_FALSE(static_cast<bool>(malformed));
    EXPECT_NE(llvm::toString(malformed.takeError()).find("bad.json"), std::string::npos);
}

TEST(CaptureTest, LoadCaptureCollectsPerCommandErrorsAndKeepsValidContexts) {
    const TemporaryLog log{
        ComputeLine("UCK_CHLKC_PACK", 1, "broken/0/") + ComputeLine("UCK_CHLKC_MATH", 1, "add_compute/42/") +
        ComputeLine("UCK_CHLKC_PACK", 2, "add_compute/42/") + DataMovementLine()};

    const CaptureResult result{llvm::cantFail(LoadCapture(CaptureFormat::kJitLog, log.path(), {}))};
    ASSERT_EQ(result.contexts.size(), 2U);
    EXPECT_EQ(result.skipped, 1U);
    ASSERT_EQ(result.errors.size(), 1U);
    EXPECT_NE(result.errors.front().find("COMPILE_FOR_TRISC=1"), std::string::npos);
}

TEST(CaptureTest, MatchesSourceFilterHandlesAbsoluteRelativeAndSuffixPaths) {
    const std::vector<std::string> empty_filters;
    EXPECT_TRUE(MatchesSourceFilter("/repo/kernels/compute/add.cpp", "/repo", empty_filters));
    EXPECT_TRUE(MatchesSourceFilter("", "", empty_filters));

    EXPECT_FALSE(MatchesSourceFilter("", "/repo", std::vector<std::string>{"add.cpp"}));

    EXPECT_TRUE(MatchesSourceFilter(
        "/repo/kernels/./compute/../compute/add.cpp",
        "/unused",
        std::vector<std::string>{"/repo/kernels/compute/add.cpp"}));

    EXPECT_TRUE(MatchesSourceFilter(
        "compute/add.cpp", "/repo/kernels", std::vector<std::string>{"/repo/kernels/compute/add.cpp"}));

    EXPECT_TRUE(MatchesSourceFilter(
        "/repo/kernels/compute/add.cpp",
        "/repo",
        std::vector<std::string>{"../kernels/compute/add.cpp"},
        "/repo/build"));
    EXPECT_FALSE(MatchesSourceFilter(
        "/repo/kernels/compute/add.cpp", "/repo", std::vector<std::string>{"../other/compute/add.cpp"}, "/repo/build"));

    EXPECT_TRUE(MatchesSourceFilter("/repo/kernels/compute/add.cpp", "/repo", std::vector<std::string>{"add.cpp"}));
    EXPECT_TRUE(
        MatchesSourceFilter("/repo/kernels/compute/add.cpp", "/repo", std::vector<std::string>{"compute/add.cpp"}));
    EXPECT_TRUE(
        MatchesSourceFilter("/repo/kernels/compute/add.cpp", "/repo", std::vector<std::string>{"./compute/add.cpp"}));
    EXPECT_TRUE(MatchesSourceFilter(
        "/repo/kernels/compute/add.cpp", "/repo", std::vector<std::string>{"x/../compute/add.cpp"}));

    EXPECT_FALSE(
        MatchesSourceFilter("/repo/kernels/compute/bad_add.cpp", "/repo", std::vector<std::string>{"add.cpp"}));
    EXPECT_FALSE(
        MatchesSourceFilter("/repo/kernels/compute/add.cpp", "/repo", std::vector<std::string>{"other/add.cpp"}));
    EXPECT_FALSE(
        MatchesSourceFilter("/repo/kernels/compute/add.cpp", "/repo", std::vector<std::string>{"/other/add.cpp"}));
    EXPECT_FALSE(MatchesSourceFilter("/repo/kernels/compute/add.cpp", "/repo", std::vector<std::string>{"."}));
    EXPECT_FALSE(MatchesSourceFilter("/repo/kernels/compute/add.cpp", "/repo", std::vector<std::string>{""}));

    EXPECT_TRUE(MatchesSourceFilter(
        "/repo/kernels/compute/add.cpp", "/repo", std::vector<std::string>{"sub.cpp", "compute/add.cpp"}));
}

TEST(CaptureTest, InspectsTtMetalTriscWrappersForFileAndInlineKernels) {
    const TemporaryDirectory root;

    const std::string legacy_dir{std::string{root.path()} + "/legacy/trisc1"};
    ASSERT_FALSE(llvm::sys::fs::create_directories(legacy_dir));
    const std::string legacy_wrapper{root.WriteFile(
        "legacy/chlkc_math.cpp",
        "#define TRISC_MATH\n"
        "#include \"defines_generated.h\"\n"
        "void kernel_main();\n"
        "#include \"/repo/kernels/add.cpp\"\n")};
    const Context legacy_ctx{
        KernelId{"add", "0", ThreadRole::kMath},
        CompileCommand{legacy_dir, "/repo/trisck.cc", {"g++", "-I..", "-c", "/repo/trisck.cc"}}};
    const std::optional<TriscWrapperInfo> legacy_info{InspectTriscWrapper(legacy_ctx)};
    ASSERT_TRUE(legacy_info.has_value());
    EXPECT_EQ(legacy_info->wrapper_path, legacy_wrapper);
    EXPECT_EQ(legacy_info->prolog_includes, (std::vector<std::string>{"defines_generated.h"}));
    EXPECT_EQ(legacy_info->kernel_source, "/repo/kernels/add.cpp");

    const std::string metal2_dir{std::string{root.path()} + "/metal2/trisc0"};
    ASSERT_FALSE(llvm::sys::fs::create_directories(metal2_dir));
    static_cast<void>(root.WriteFile(
        "metal2/chlkc_unpack.cpp",
        "#define TRISC_UNPACK\n"
        "#include \"defines_generated.h\"\n"
        "#include \"kernel_bindings_generated.h\"\n"
        "#include \"kernel_args_generated.h\"\n"
        "#include \"named_args_generated.h\"\n"
        "void kernel_main();\n"
        "#include \"/repo/kernels/m2.cpp\"\n"));
    const Context metal2_ctx{
        KernelId{"m2", "1", ThreadRole::kUnpack},
        CompileCommand{metal2_dir, "/repo/trisck.cc", {"g++", "-c", "/repo/trisck.cc"}}};
    const std::optional<TriscWrapperInfo> metal2_info{InspectTriscWrapper(metal2_ctx)};
    ASSERT_TRUE(metal2_info.has_value());
    EXPECT_EQ(
        metal2_info->prolog_includes,
        (std::vector<std::string>{
            "defines_generated.h",
            "kernel_bindings_generated.h",
            "kernel_args_generated.h",
            "named_args_generated.h"}));
    EXPECT_EQ(metal2_info->kernel_source, "/repo/kernels/m2.cpp");

    const std::string inline_dir{std::string{root.path()} + "/inline/trisc2"};
    ASSERT_FALSE(llvm::sys::fs::create_directories(inline_dir));
    static_cast<void>(root.WriteFile(
        "inline/chlkc_pack.cpp",
        "#define TRISC_PACK\n"
        "#include \"defines_generated.h\"\n"
        "void kernel_main();\n"
        "#ifdef NEVER_SET\n"
        "#include \"nonexistent.h\"\n"
        "#endif\n"
        "void kernel_main() {}\n"));
    const Context inline_ctx{
        KernelId{"inline_k", "2", ThreadRole::kPack},
        CompileCommand{inline_dir, "/repo/trisck.cc", {"g++", "-c", "/repo/trisck.cc"}}};
    const std::optional<TriscWrapperInfo> inline_info{InspectTriscWrapper(inline_ctx)};
    ASSERT_TRUE(inline_info.has_value());
    EXPECT_EQ(inline_info->prolog_includes, (std::vector<std::string>{"defines_generated.h"}));
    EXPECT_TRUE(inline_info->kernel_source.empty());

    const Context plain_ctx{
        KernelId{"plain", "0", ThreadRole::kMath},
        CompileCommand{std::string{root.path()} + "/plain", "/repo/trisck.cc", {"g++", "-c", "/repo/trisck.cc"}}};
    EXPECT_FALSE(InspectTriscWrapper(plain_ctx).has_value());
}

TEST(SourcePositionTest, FormatsAndOrdersPositions) {
    EXPECT_TRUE(SourcePosition{}.empty());
    EXPECT_EQ(SourcePosition{}.Format(), "<invalid>");
    EXPECT_EQ((SourcePosition{"a.cpp", 0, 0}).Format(), "a.cpp");
    EXPECT_EQ((SourcePosition{"a.cpp", 12, 0}).Format(), "a.cpp:12");
    EXPECT_EQ((SourcePosition{"a.cpp", 12, 5}).Format(), "a.cpp:12:5");

    const SourcePosition a{"a.cpp", 10, 2};
    const SourcePosition b{"a.cpp", 10, 5};
    const SourcePosition c{"a.cpp", 11, 1};
    const SourcePosition d{"b.cpp", 1, 1};
    EXPECT_LT(a, b);
    EXPECT_LT(b, c);
    EXPECT_LT(c, d);
    EXPECT_EQ(a, (SourcePosition{"a.cpp", 10, 2}));
}

}  // namespace
}  // namespace tt::lint
