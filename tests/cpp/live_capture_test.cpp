#include "ttkl/cli/live_capture.hpp"

#include <array>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/capture.hpp"

namespace tt::lint {
namespace {

class TempCaptureSpace {
    llvm::SmallString<256> path_;

public:
    TempCaptureSpace() { EXPECT_FALSE(llvm::sys::fs::createUniqueDirectory("ttkl-live-capture-test", path_)); }

    TempCaptureSpace(const TempCaptureSpace&) = delete;
    TempCaptureSpace(TempCaptureSpace&&) = delete;
    TempCaptureSpace& operator=(const TempCaptureSpace&) = delete;
    TempCaptureSpace& operator=(TempCaptureSpace&&) = delete;
    ~TempCaptureSpace() {
        if (!path_.empty()) {
            EXPECT_FALSE(llvm::sys::fs::remove_directories(path_));
        }
    }

    [[nodiscard]] std::string Join(llvm::StringRef child) const {
        llvm::SmallString<256> full{path_};
        llvm::sys::path::append(full, child);
        return std::string{full};
    }
};

void WriteScript(const std::string& path, std::string_view contents) {
    ASSERT_FALSE(llvm::sys::fs::create_directories(llvm::sys::path::parent_path(path)));
    std::error_code ec;
    llvm::raw_fd_ostream out{path, ec};
    ASSERT_FALSE(ec) << ec.message();
    out << contents;
    out.close();
    ASSERT_FALSE(llvm::sys::fs::setPermissions(path, llvm::sys::fs::all_exe | llvm::sys::fs::all_read));
}

void WritePlainFile(const std::string& path, std::string_view contents) {
    ASSERT_FALSE(llvm::sys::fs::create_directories(llvm::sys::path::parent_path(path)));
    std::error_code ec;
    llvm::raw_fd_ostream out{path, ec};
    ASSERT_FALSE(ec) << ec.message();
    out << contents;
}

[[nodiscard]] std::string ReadText(const std::string& path) {
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buf{llvm::MemoryBuffer::getFile(path)};
    return buf ? std::string{(*buf)->getBuffer()} : std::string{};
}

TEST(LiveCaptureTest, CapturesVerbatimArgvLogHeadersAndVerifiesFullContext) {
    const TempCaptureSpace space;
    const std::string mock_gpp{space.Join("sfpi/compiler/bin/riscv-tt-elf-g++")};
    WriteScript(mock_gpp, "#!/bin/sh\nexit 0\n");

    const std::string trisck_src{space.Join("repo/trisck.cc")};
    WritePlainFile(trisck_src, "void kernel_main() {}\n");

    const std::string host_app{space.Join("mock_host_app.sh")};
    WriteScript(
        host_app,
        "#!/bin/sh\n"
        "set -eu\n"
        "test \"$TT_METAL_FORCE_JIT_COMPILE\" = \"1\"\n"
        "test \"$TT_METAL_LOG_KERNELS_COMPILE_COMMANDS\" = \"1\"\n"
        "test \"$TT_LOGGER_LEVEL\" = \"info\"\n"
        "test \"$TT_METAL_CCACHE_KERNEL_SUPPORT\" = \"1\"\n"
        "test -z \"${TT_METAL_JIT_SERVER_ENABLE:-}\"\n"
        "KDIR=\"$TT_METAL_CACHE/kernels/add_compute/99\"\n"
        "PDIR=\"$TT_METAL_CACHE/pch/abc\"\n"
        "mkdir -p \"$KDIR/trisc0\" \"$KDIR/trisc1\" \"$KDIR/trisc2\" \"$KDIR/brisc\" \"$PDIR\"\n"
        "echo '#pragma once' > \"$KDIR/defines_generated.h\"\n"
        "echo '#pragma once' > \"$KDIR/chlkc_descriptors.h\"\n"
        "echo 'void kernel_main();' > \"$KDIR/chlkc_unpack.cpp\"\n"
        "echo 'void kernel_main();' > \"$KDIR/chlkc_math.cpp\"\n"
        "echo 'void kernel_main();' > \"$KDIR/chlkc_pack.cpp\"\n"
        "echo '#pragma once' > \"$PDIR/pch.h\"\n"
        "run_role() {\n"
        "  idx=\"$1\"; def=\"$2\"; dir=\"$KDIR/trisc$idx\"\n"
        "  echo \"info | BuildKernels | g++ compile cmd: " +
            mock_gpp +
            " -mcpu=tt-wh-tensix -I.. -include $PDIR/pch.h -D$def -DCOMPILE_FOR_TRISC=$idx -DKERNEL_BUILD "
            "-DFULL_KERNEL_NAME=\\\"add_compute/99/\\\" -c -o $dir/trisck.o " +
            trisck_src +
            " (build.cpp:877)\"\n"
            "  (cd \"$dir\" && ccache sloppiness=pch_defines,time_macros \"" +
            mock_gpp +
            "\" -mcpu=tt-wh-tensix -I.. \"-I/dir with spaces/inc\" -include \"$PDIR/pch.h\" "
            "-D\"$def\" \"-DCOMPILE_FOR_TRISC=$idx\" -DKERNEL_BUILD "
            "'-DFULL_KERNEL_NAME=\"add_compute/99/\"' -c -o \"$dir/trisck.o\" \"" +
            trisck_src +
            "\")\n"
            "}\n"
            "run_role 0 UCK_CHLKC_UNPACK\n"
            "run_role 1 UCK_CHLKC_MATH\n"
            "run_role 2 UCK_CHLKC_PACK\n"
            "(cd \"$KDIR/brisc\" && ccache sloppiness=pch_defines \"" +
            mock_gpp + R"(" -mcpu=tt-wh -DCOMPILE_FOR_BRISC -DKERNEL_BUILD -c -o "$KDIR/brisc/brisck.o" ")" +
            trisck_src +
            "\")\n"
            "echo 'HOST_APP_DONE'\n");

    LiveCaptureOptions options;
    options.output_dir = space.Join("out_capture");
    options.command = {host_app};
    options.shim_executable = TTKL_CAPTURE_SHIM_PATH;
    options.verify_translation = false;

    std::string teed;
    std::string status;
    llvm::raw_string_ostream tee_stream{teed};
    llvm::raw_string_ostream status_stream{status};

    const LiveCaptureResult result{llvm::cantFail(RunLiveCapture(options, tee_stream, status_stream))};
    EXPECT_EQ(result.child_exit_code, 0);
    EXPECT_EQ(result.method, CaptureMethod::kArgvShim);
    EXPECT_TRUE(result.verification.ok()) << status;
    EXPECT_EQ(result.verification.contexts.size(), 3U);
    EXPECT_EQ(result.verification.skipped_commands, 1U);
    EXPECT_TRUE(result.verification.warnings.empty());
    EXPECT_TRUE(result.verification.errors.empty());

    EXPECT_NE(teed.find("HOST_APP_DONE"), std::string::npos);
    EXPECT_NE(ReadText(result.jit_log_path).find("HOST_APP_DONE"), std::string::npos);
    EXPECT_FALSE(llvm::sys::fs::exists(space.Join("out_capture/.shim")));

    const std::vector<CompileCommand> saved{llvm::cantFail(ReadCompileCommands(result.compile_commands_path))};
    ASSERT_EQ(saved.size(), 4U);
    bool found_spaced_include{false};
    for (const std::string& arg : saved[0].arguments) {
        if (arg == "-I/dir with spaces/inc") {
            found_spaced_include = true;
        }
    }
    EXPECT_TRUE(found_spaced_include);

    const llvm::json::Value manifest = llvm::cantFail(llvm::json::parse(ReadText(result.manifest_path)));
    const llvm::json::Object* root{manifest.getAsObject()};
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(root->getString("capture_method"), "argv-shim");
    EXPECT_EQ(root->getBoolean("ok"), true);
    ASSERT_EQ(root->getArray("contexts")->size(), 3U);

    const std::string kernel_root{result.cache_dir + "/kernels/add_compute/99"};
    ASSERT_FALSE(llvm::sys::fs::remove(kernel_root + "/defines_generated.h"));
    ASSERT_FALSE(llvm::sys::fs::remove(result.cache_dir + "/pch/abc/pch.h"));

    const CaptureVerification broken{
        VerifyCapture(result.capture_dir, result.compile_commands_path, result.jit_log_path, false)};
    EXPECT_FALSE(broken.ok());
    ASSERT_EQ(broken.contexts.size(), 3U);
    EXPECT_FALSE(broken.contexts[0].ok());
    EXPECT_GE(broken.contexts[0].missing_files.size(), 2U);
}

TEST(LiveCaptureTest, FallsBackToJitLogAndWarnsOnMissingRoles) {
    const TempCaptureSpace space;
    const std::string mock_gpp{space.Join("sfpi/compiler/bin/riscv-tt-elf-g++")};
    WriteScript(mock_gpp, "#!/bin/sh\nexit 0\n");

    const std::string trisck_src{space.Join("repo/trisck.cc")};
    WritePlainFile(trisck_src, "void kernel_main() {}\n");

    const std::string host_app{space.Join("fallback_app.sh")};
    WriteScript(
        host_app,
        "#!/bin/sh\n"
        "set -eu\n"
        "unset TT_METAL_CCACHE_KERNEL_SUPPORT\n"
        "KDIR=\"$TT_METAL_CACHE/kernels/sub_compute/7\"\n"
        "mkdir -p \"$KDIR/trisc0\" \"$KDIR/trisc1\"\n"
        "echo '#pragma once' > \"$KDIR/defines_generated.h\"\n"
        "echo '#pragma once' > \"$KDIR/chlkc_descriptors.h\"\n"
        "echo 'void kernel_main();' > \"$KDIR/chlkc_unpack.cpp\"\n"
        "echo 'void kernel_main();' > \"$KDIR/chlkc_math.cpp\"\n"
        "echo \"info | BuildKernels | g++ compile cmd: " +
            mock_gpp +
            " -mcpu=tt-wh-tensix -I.. -DUCK_CHLKC_UNPACK -DCOMPILE_FOR_TRISC=0 -DKERNEL_BUILD "
            "-DFULL_KERNEL_NAME=\\\"sub_compute/7/\\\" -c -o $KDIR/trisc0/trisck.o " +
            trisck_src +
            " (build.cpp:877)\"\n"
            "echo \"info | BuildKernels | g++ compile cmd: " +
            mock_gpp +
            " -mcpu=tt-wh-tensix -I.. -DUCK_CHLKC_MATH -DCOMPILE_FOR_TRISC=1 -DKERNEL_BUILD "
            "-DFULL_KERNEL_NAME=\\\"sub_compute/7/\\\" -c -o $KDIR/trisc1/trisck.o " +
            trisck_src + " (build.cpp:877)\"\n");

    LiveCaptureOptions options;
    options.output_dir = space.Join("fallback_capture");
    options.command = {host_app};
    options.shim_executable = TTKL_CAPTURE_SHIM_PATH;
    options.tee_to_terminal = false;
    options.verify_translation = false;

    std::string teed;
    std::string status;
    llvm::raw_string_ostream tee_stream{teed};
    llvm::raw_string_ostream status_stream{status};

    const LiveCaptureResult result{llvm::cantFail(RunLiveCapture(options, tee_stream, status_stream))};
    EXPECT_EQ(result.child_exit_code, 0);
    EXPECT_EQ(result.method, CaptureMethod::kJitLogFallback);
    EXPECT_TRUE(teed.empty());
    EXPECT_TRUE(result.verification.ok());
    ASSERT_EQ(result.verification.contexts.size(), 2U);

    bool saw_fallback_warning{false};
    bool saw_missing_pack_warning{false};
    for (const std::string& warning : result.verification.warnings) {
        if (warning.find("fell back to jit.log") != std::string::npos) {
            saw_fallback_warning = true;
        }
        if (warning.find("missing TRISC role(s): pack") != std::string::npos) {
            saw_missing_pack_warning = true;
        }
    }
    EXPECT_TRUE(saw_fallback_warning);
    EXPECT_TRUE(saw_missing_pack_warning);
}

TEST(LiveCaptureTest, PreservesChildFailureExitCodeAndReportsEmptyCapture) {
    const TempCaptureSpace space;
    const std::string failing_app{space.Join("fail.sh")};
    WriteScript(failing_app, "#!/bin/sh\necho 'boom' >&2\nexit 42\n");

    LiveCaptureOptions options;
    options.output_dir = space.Join("failed_capture");
    options.command = {failing_app};
    options.shim_executable = TTKL_CAPTURE_SHIM_PATH;
    options.tee_to_terminal = false;
    options.verify_translation = false;

    std::string teed;
    std::string status;
    llvm::raw_string_ostream tee_stream{teed};
    llvm::raw_string_ostream status_stream{status};

    const LiveCaptureResult result{llvm::cantFail(RunLiveCapture(options, tee_stream, status_stream))};
    EXPECT_EQ(result.child_exit_code, 42);
    EXPECT_FALSE(result.verification.ok());
    EXPECT_NE(ReadText(result.jit_log_path).find("boom"), std::string::npos);
    ASSERT_FALSE(result.verification.errors.empty());
    EXPECT_NE(result.verification.errors.front().find("no compute kernel"), std::string::npos);
}

TEST(LiveCaptureTest, FindsForcedHeadersInIncludeDirectories) {
    const TempCaptureSpace space;
    const std::string directory{space.Join("kernel/work")};
    WritePlainFile(directory + "/kernel.cpp", "void kernel_main() {}\n");
    for (const std::string name : {"generated.h", "defines_generated.h", "chlkc_descriptors.h"}) {
        WritePlainFile(space.Join("kernel/" + name), "#pragma once\n");
    }
    WritePlainFile(space.Join("kernel/chlkc_math.cpp"), "void kernel_main();\n#include \"work/kernel.cpp\"\n");
    const llvm::json::Value database = llvm::json::Array{llvm::json::Object{
        {"directory", directory},
        {"file", "kernel.cpp"},
        {"arguments",
         {"riscv-tt-elf-g++",
          "-I..",
          "-include",
          "generated.h",
          "-DKERNEL_BUILD",
          "-DUCK_CHLKC_MATH",
          "-DCOMPILE_FOR_TRISC=1",
          "-DFULL_KERNEL_NAME=\"kernel/1\"",
          "-c",
          "kernel.cpp"}}}};
    const std::string path{space.Join("compile_commands.json")};
    WritePlainFile(path, llvm::formatv("{0}", database).str());

    const auto found{VerifyCapture(space.Join("kernel"), path, {}, false)};
    ASSERT_EQ(found.contexts.size(), 1U) << llvm::join(found.errors, "\n");
    EXPECT_TRUE(found.contexts.front().ok());

    ASSERT_FALSE(llvm::sys::fs::remove(space.Join("kernel/generated.h")));
    const auto missing{VerifyCapture(space.Join("kernel"), path, {}, false)};
    ASSERT_EQ(missing.contexts.size(), 1U);
    EXPECT_EQ(missing.contexts.front().missing_files.size(), 1U);
}

TEST(LiveCaptureTest, KeepsACacheDirectoryOfAnotherProgram) {
    const TempCaptureSpace space;
    const std::string foreign_file{space.Join("project/cache/data.txt")};
    WritePlainFile(foreign_file, "data");

    LiveCaptureOptions options;
    options.output_dir = space.Join("project");
    options.command = {"/bin/true"};
    auto result{RunLiveCapture(options, llvm::nulls(), llvm::nulls())};
    ASSERT_FALSE(static_cast<bool>(result));
    EXPECT_NE(llvm::toString(result.takeError()).find("earlier capture"), std::string::npos);
    EXPECT_TRUE(llvm::sys::fs::exists(foreign_file));
}

TEST(LiveCaptureTest, ClearsStaleCacheDeduplicatesTempOutputsAndVerifiesWrapperIncludes) {
    const TempCaptureSpace space;
    const std::string mock_gpp{space.Join("sfpi/compiler/bin/riscv-tt-elf-g++")};
    WriteScript(mock_gpp, "#!/bin/sh\nexit 0\n");

    const std::string trisck_src{space.Join("repo/trisck.cc")};
    WritePlainFile(trisck_src, "void kernel_main() {}\n");
    const std::string user_kernel{space.Join("repo/my_compute.cpp")};
    WritePlainFile(user_kernel, "void kernel_main() {}\n");

    const std::string cap_dir{space.Join("reused_capture")};
    const std::string stale_file{cap_dir + "/cache/old_run/defines_generated.h"};
    WritePlainFile(stale_file, "#pragma once\n");
    ASSERT_TRUE(llvm::sys::fs::exists(stale_file));
    WritePlainFile(cap_dir + "/jit.log", "");

    const std::string host_app{space.Join("host_dedup.sh")};
    WriteScript(
        host_app,
        "#!/bin/sh\n"
        "set -eu\n"
        "KDIR=\"$TT_METAL_CACHE/kernels/k_dedup/55\"\n"
        "mkdir -p \"$KDIR/trisc0\" \"$KDIR/trisc1\" \"$KDIR/trisc2\"\n"
        "printf '#pragma once\\n' > \"$KDIR/defines_generated.h\"\n"
        "printf '#pragma once\\n' > \"$KDIR/chlkc_descriptors.h\"\n"
        "printf '#pragma once\\n' > \"$KDIR/named_args_generated.h\"\n"
        "for pair in 'chlkc_unpack.cpp:TRISC_UNPACK' 'chlkc_math.cpp:TRISC_MATH' 'chlkc_pack.cpp:TRISC_PACK'; do\n"
        "  f=\"${pair%%:*}\"; m=\"${pair##*:}\"\n"
        "  printf '#define %s\\n#include \"defines_generated.h\"\\n#include \"named_args_generated.h\"\\n"
        "void kernel_main();\\n#include \"%s\"\\n' \"$m\" \"" +
            user_kernel +
            "\" > \"$KDIR/$f\"\n"
            "done\n"
            "compile_twice() {\n"
            "  idx=\"$1\"; def=\"$2\"; dir=\"$KDIR/trisc$idx\"\n"
            "  for tag in 1111 2222; do\n"
            "    (cd \"$dir\" && ccache sloppiness=pch_defines \"" +
            mock_gpp +
            "\" -mcpu=tt-wh-tensix -I.. \"-D$def\" \"-DCOMPILE_FOR_TRISC=$idx\" -DKERNEL_BUILD "
            "'-DFULL_KERNEL_NAME=\"k_dedup/55/\"' -c -o \"$dir/trisck.$tag.tmp.o\" \"" +
            trisck_src +
            "\" -MF \"$dir/trisck.$tag.tmp.d\")\n"
            "  done\n"
            "}\n"
            "compile_twice 0 UCK_CHLKC_UNPACK\n"
            "compile_twice 1 UCK_CHLKC_MATH\n"
            "compile_twice 2 UCK_CHLKC_PACK\n");

    LiveCaptureOptions options;
    options.output_dir = cap_dir;
    options.command = {host_app};
    options.shim_executable = TTKL_CAPTURE_SHIM_PATH;
    options.tee_to_terminal = false;
    options.verify_translation = false;

    std::string teed;
    std::string status;
    llvm::raw_string_ostream tee_stream{teed};
    llvm::raw_string_ostream status_stream{status};

    const LiveCaptureResult result{llvm::cantFail(RunLiveCapture(options, tee_stream, status_stream))};
    EXPECT_EQ(result.child_exit_code, 0);
    EXPECT_FALSE(llvm::sys::fs::exists(stale_file));
    EXPECT_TRUE(result.verification.ok());
    ASSERT_EQ(result.verification.contexts.size(), 3U);
    EXPECT_EQ(result.verification.contexts[0].kernel_source, user_kernel);

    const std::vector<CompileCommand> saved{llvm::cantFail(ReadCompileCommands(result.compile_commands_path))};
    EXPECT_EQ(saved.size(), 3U);

    const llvm::json::Value manifest = llvm::cantFail(llvm::json::parse(ReadText(result.manifest_path)));
    const llvm::json::Array* contexts{manifest.getAsObject()->getArray("contexts")};
    ASSERT_NE(contexts, nullptr);
    ASSERT_EQ(contexts->size(), 3U);
    EXPECT_EQ((*contexts)[0].getAsObject()->getString("kernel_source"), user_kernel);

    const std::string kernel_root{result.cache_dir + "/kernels/k_dedup/55"};
    ASSERT_FALSE(llvm::sys::fs::remove(kernel_root + "/named_args_generated.h"));
    const CaptureVerification missing_named{
        VerifyCapture(result.capture_dir, result.compile_commands_path, result.jit_log_path, false)};
    EXPECT_FALSE(missing_named.ok());

    WritePlainFile(kernel_root + "/named_args_generated.h", "#pragma once\n");
    WritePlainFile(kernel_root + "/defines_generated.h", "");
    const CaptureVerification empty_defines{
        VerifyCapture(result.capture_dir, result.compile_commands_path, result.jit_log_path, false)};
    EXPECT_FALSE(empty_defines.ok());

    WritePlainFile(kernel_root + "/defines_generated.h", "#pragma once\n");
    ASSERT_FALSE(llvm::sys::fs::remove(user_kernel));
    const CaptureVerification missing_kernel_src{
        VerifyCapture(result.capture_dir, result.compile_commands_path, result.jit_log_path, false)};
    EXPECT_FALSE(missing_kernel_src.ok());
}

TEST(LiveCaptureCliTest, RejectsInvalidSubcommandCombinationsAndRespectsCaptureDirPrecedence) {
    const TempCaptureSpace space;
    const std::string ttkl{TTKL_BIN_PATH};
    const std::string out_file{space.Join("cli_out.txt")};
    const std::string err_file{space.Join("cli_err.txt")};
    const std::array<std::optional<llvm::StringRef>, 3> redirects{
        std::nullopt, std::optional<llvm::StringRef>{out_file}, std::optional<llvm::StringRef>{err_file}};

    EXPECT_EQ(llvm::sys::ExecuteAndWait(ttkl, {"tt-kernel-lint", "capture"}, std::nullopt, redirects), 2);
    EXPECT_EQ(llvm::sys::ExecuteAndWait(ttkl, {"tt-kernel-lint", "--"}, std::nullopt, redirects), 2);
    EXPECT_EQ(
        llvm::sys::ExecuteAndWait(ttkl, {"tt-kernel-lint", "check", "--", "echo", "hi"}, std::nullopt, redirects), 2);
    EXPECT_EQ(
        llvm::sys::ExecuteAndWait(
            ttkl, {"tt-kernel-lint", "capture", "--jit-log", "a.log", "--", "echo"}, std::nullopt, redirects),
        2);
    EXPECT_EQ(
        llvm::sys::ExecuteAndWait(ttkl, {"tt-kernel-lint", "-p", "build", "--", "echo"}, std::nullopt, redirects), 2);
    EXPECT_EQ(
        llvm::sys::ExecuteAndWait(ttkl, {"tt-kernel-lint", "check", "-o", "a", "-p", "b"}, std::nullopt, redirects), 2);
    EXPECT_EQ(
        llvm::sys::ExecuteAndWait(ttkl, {"tt-kernel-lint", "--checks=-*", "--", "/bin/false"}, std::nullopt, redirects),
        2);

    const std::string missing_dir{space.Join("not_captured_yet")};
    const std::string fake_env_log{"TTKL_INPUT_LOG=" + space.Join("should_be_ignored.log")};
    const std::vector<llvm::StringRef> env{fake_env_log, "PATH=/usr/bin:/bin"};
    EXPECT_EQ(
        llvm::sys::ExecuteAndWait(
            ttkl, {"tt-kernel-lint", "check", "-o", missing_dir}, llvm::ArrayRef<llvm::StringRef>{env}, redirects),
        2);
    const std::string missing_err{ReadText(err_file)};
    EXPECT_NE(missing_err.find("compile_commands.json"), std::string::npos);
    EXPECT_NE(missing_err.find("tt-kernel-lint capture --"), std::string::npos);
}

#ifdef TTKL_SOURCE_DIR

void ReplaceAllStrings(std::string& text, std::string_view from, std::string_view to) {
    for (std::size_t pos{text.find(from)}; pos != std::string::npos; pos = text.find(from, pos + to.size())) {
        text.replace(pos, from.size(), to);
    }
}

TEST(LiveCaptureCliTest, RunsTwoStepAndOneStepWormholeCaptureAndLintEndToEnd) {
    const char* sfpi_root{std::getenv("TTKL_SFPI_ROOT")};
    if (sfpi_root == nullptr || *sfpi_root == '\0') {
        GTEST_SKIP() << "set TTKL_SFPI_ROOT to an SFPI 7.90.0 installation";
    }
    const std::string source_dir{TTKL_SOURCE_DIR};
    const std::string metal_root{source_dir + "/tt-metal"};
    if (!llvm::sys::fs::exists(metal_root + "/tt_metal/hw/firmware/src/tt-1xx/trisck.cc")) {
        GTEST_SKIP() << "the tt-metal submodule is not checked out";
    }

    const TempCaptureSpace space;
    const std::string fixture_dir{source_dir + "/tests/fixtures/wormhole_add_compute"};
    const std::string kernel_copy{space.Join("add_compute.cpp")};
    const std::string original_kernel{ReadText(source_dir + "/example_kernel/device/compute/add_compute.cpp")};
    WritePlainFile(kernel_copy, original_kernel);

    const std::string mock_jit_host{space.Join("run_mock_wormhole_jit.sh")};
    const std::string sfpi_gpp{std::string{sfpi_root} + "/compiler/bin/riscv-tt-elf-g++"};
    const std::string trisck{metal_root + "/tt_metal/hw/firmware/src/tt-1xx/trisck.cc"};
    WriteScript(
        mock_jit_host,
        "#!/bin/sh\n"
        "set -eu\n"
        "KDIR=\"$TT_METAL_CACHE/5032861097226391347/kernels/add_compute/8174652301937721\"\n"
        "PDIR=\"$TT_METAL_CACHE/pch/1f2e3d4c5b6a7980\"\n"
        "mkdir -p \"$KDIR/trisc0\" \"$KDIR/trisc1\" \"$KDIR/trisc2\" \"$PDIR\"\n"
        "printf '#pragma once\\n' > \"$KDIR/defines_generated.h\"\n"
        "cp \"" +
            fixture_dir +
            "/chlkc_descriptors.h\" \"$KDIR/chlkc_descriptors.h\"\n"
            "cp \"" +
            metal_root +
            "/tt_metal/hw/inc/internal/pch.h\" \"$PDIR/pch.h\"\n"
            "printf 'not a clang pch' > \"$PDIR/pch.h.gch\"\n"
            "write_wrap() {\n"
            "  printf '#define %s\\n#include \"defines_generated.h\"\\nvoid kernel_main();\\n#include \"%s\"\\n' "
            "\"$2\" \"" +
            kernel_copy +
            "\" > \"$KDIR/$1\"\n"
            "}\n"
            "write_wrap chlkc_unpack.cpp TRISC_UNPACK\n"
            "write_wrap chlkc_math.cpp TRISC_MATH\n"
            "write_wrap chlkc_pack.cpp TRISC_PACK\n"
            "compile_role() {\n"
            "  idx=\"$1\"; def=\"$2\"; proc=\"$3\"; dir=\"$KDIR/trisc$idx\"\n"
            "  (cd \"$dir\" && ccache sloppiness=pch_defines,time_macros \"" +
            sfpi_gpp +
            "\" -O3 -std=c++17 -ftt-nttp -ftt-constinit -ftt-consteval -ftt-no-dyninit -flto=1 -flto-partition=one "
            "-ffast-math -fno-finite-math-only -fsigned-zeros -fno-associative-math -fno-exceptions -fno-rtti "
            "-fno-use-cxa-atexit -MMD -Wall -Werror -Wno-error=deprecated-declarations "
            "-Wno-error=multistatement-macros -Wno-error=parentheses -Wno-error=unused-but-set-variable "
            "-Wno-unused-variable -Wno-unused-function --param=min-pagesize=0 -mcpu=tt-wh-tensix -Winvalid-pch "
            "-Wno-error=invalid-pch -I. -I.. "
            "-I\"" +
            metal_root + "/\" -I\"" + metal_root + "/ttnn\" -I\"" + metal_root + "/ttnn/cpp\" -I\"" + metal_root +
            "/tt_metal/hw/inc\" -I\"" + metal_root + "/tt_metal/tt-llk/common\" -I\"" + metal_root +
            "/tt_metal/tt-llk/tools/include\" -I\"" + metal_root + "/tt_metal/hostdevcommon/api\" -I\"" + metal_root +
            "/tt_metal/api/\" -I\"" + std::string{sfpi_root} + "/include\" -I\"" + metal_root +
            "/tt_metal/hw/ckernels/wormhole_b0/metal/common\" -I\"" + metal_root +
            "/tt_metal/hw/ckernels/wormhole_b0/metal/llk_io\" -I\"" + metal_root +
            "/tt_metal/hw/inc/internal/tt-1xx\" -I\"" + metal_root +
            "/tt_metal/hw/inc/internal/tt-1xx/wormhole\" -I\"" + metal_root +
            "/tt_metal/hw/inc/internal/tt-1xx/wormhole/wormhole_b0_defines\" -I\"" + metal_root +
            "/tt_metal/hw/inc/internal/tt-1xx/wormhole/noc\" -I\"" + metal_root +
            "/tt_metal/tt-llk/tt_llk_wormhole_b0/common/inc\" -I\"" + metal_root +
            "/tt_metal/tt-llk/tt_llk_wormhole_b0/llk_lib\" -I\"" + metal_root +
            "/tt_metal/hw/ckernels/wormhole_b0/metal/llk_api\" -I\"" + metal_root +
            "/tt_metal/hw/ckernels/wormhole_b0/metal/llk_api/llk_sfpu\" "
            "-include \"$PDIR/pch.h\" -DIS_NOT_POW2_NUM_DRAM_BANKS=1 -DLOG_BASE_2_OF_NUM_L1_BANKS=6 "
            "-DNUM_DRAM_BANKS=12 -DNUM_L1_BANKS=64 -DPCIE_NOC_X=0 -DPCIE_NOC_Y=3 -DTENSIX_FIRMWARE -DLOCAL_MEM_EN=0 "
            "\"-DPROCESSOR_INDEX=$proc\" \"-D$def\" \"-DCOMPILE_FOR_TRISC=$idx\" -DPROGRAMMABLE_CORE_TYPE=0 "
            "-DARCH_WORMHOLE -DDISPATCH_MESSAGE_ADDR=4294836224 -DKERNEL_BUILD "
            "'-DFULL_KERNEL_NAME=\"add_compute/8174652301937721\"' "
            "-c -o \"$dir/trisck.o\" \"" +
            trisck +
            "\" -MF \"$dir/trisck.d\")\n"
            "}\n"
            "compile_role 0 UCK_CHLKC_UNPACK 2\n"
            "compile_role 1 UCK_CHLKC_MATH 3\n"
            "compile_role 2 UCK_CHLKC_PACK 4\n");

    const std::string ttkl{TTKL_BIN_PATH};
    const std::string cap_dir{space.Join("session1")};
    const std::string out_file{space.Join("out.json")};
    const std::string err_file{space.Join("err.txt")};
    const std::array<std::optional<llvm::StringRef>, 3> redirects{
        std::nullopt, std::optional<llvm::StringRef>{out_file}, std::optional<llvm::StringRef>{err_file}};

    const int rc_capture{llvm::sys::ExecuteAndWait(
        ttkl, {"tt-kernel-lint", "capture", "-o", cap_dir, "-q", "--", mock_jit_host}, std::nullopt, redirects)};
    ASSERT_EQ(rc_capture, 0) << ReadText(err_file);

    const int rc_check_clean{llvm::sys::ExecuteAndWait(
        ttkl,
        {"tt-kernel-lint", "check", "-o", cap_dir, "--role=math", "--format=json", "-q"},
        std::nullopt,
        redirects)};
    ASSERT_EQ(rc_check_clean, 0) << ReadText(err_file);
    const llvm::json::Value clean_json = llvm::cantFail(llvm::json::parse(ReadText(out_file)));
    EXPECT_EQ(clean_json.getAsObject()->getArray("sites")->size(), 0U);

    std::string broken_kernel{original_kernel};
    ReplaceAllStrings(broken_kernel, "add_init(cb_in0, cb_in1);", "");
    WritePlainFile(kernel_copy, broken_kernel);

    const int rc_one_step{llvm::sys::ExecuteAndWait(
        ttkl,
        {"tt-kernel-lint", "-o", space.Join("session2"), "--role=math", "--format=json", "-q", "--", mock_jit_host},
        std::nullopt,
        redirects)};
    EXPECT_EQ(rc_one_step, 1) << ReadText(err_file);
    const llvm::json::Value broken_json = llvm::cantFail(llvm::json::parse(ReadText(out_file)));
    ASSERT_NE(broken_json.getAsObject(), nullptr);
    EXPECT_GE(broken_json.getAsObject()->getArray("sites")->size(), 1U);
}

TEST(LiveCaptureCliTest, CapturesAndLintsMultipleTtMetalProgrammingExampleKernels) {
    const char* sfpi_root{std::getenv("TTKL_SFPI_ROOT")};
    if (sfpi_root == nullptr || *sfpi_root == '\0') {
        GTEST_SKIP() << "set TTKL_SFPI_ROOT to an SFPI 7.90.0 installation";
    }
    const std::string source_dir{TTKL_SOURCE_DIR};
    const std::string metal_root{source_dir + "/tt-metal"};
    if (!llvm::sys::fs::exists(metal_root + "/tt_metal/hw/firmware/src/tt-1xx/trisck.cc")) {
        GTEST_SKIP() << "the tt-metal submodule is not checked out";
    }

    const TempCaptureSpace space;
    const std::string fixture_dir{source_dir + "/tests/fixtures/wormhole_add_compute"};
    const std::string sfpi_gpp{std::string{sfpi_root} + "/compiler/bin/riscv-tt-elf-g++"};
    const std::string trisck{metal_root + "/tt_metal/hw/firmware/src/tt-1xx/trisck.cc"};
    const std::string examples_dir{metal_root + "/tt_metal/programming_examples"};

    const std::string multi_jit_script{space.Join("run_ttmetal_examples_jit.sh")};
    WriteScript(
        multi_jit_script,
        "#!/usr/bin/env bash\n"
        "set -euo pipefail\n"
        "PDIR=\"$TT_METAL_CACHE/pch/1f2e3d4c5b6a7980\"\n"
        "mkdir -p \"$PDIR\"\n"
        "cp \"" +
            metal_root +
            "/tt_metal/hw/inc/internal/pch.h\" \"$PDIR/pch.h\"\n"
            "printf 'not a clang pch' > \"$PDIR/pch.h.gch\"\n"
            "compile_kernel() {\n"
            "  local kname=\"$1\" variant=\"$2\" ksrc=\"$3\" extra_def=\"$4\"\n"
            "  local kdir=\"$TT_METAL_CACHE/5032861097226391347/kernels/$kname/$variant\"\n"
            "  mkdir -p \"$kdir/trisc0\" \"$kdir/trisc1\" \"$kdir/trisc2\"\n"
            "  printf '#pragma once\\n' > \"$kdir/defines_generated.h\"\n"
            "  cp \"" +
            fixture_dir +
            "/chlkc_descriptors.h\" \"$kdir/chlkc_descriptors.h\"\n"
            "  for pair in 'chlkc_unpack.cpp:TRISC_UNPACK' 'chlkc_math.cpp:TRISC_MATH' 'chlkc_pack.cpp:TRISC_PACK'; "
            "do\n"
            "    local f=\"${pair%%:*}\" m=\"${pair##*:}\"\n"
            "    printf '#define %s\\n#include \"defines_generated.h\"\\nvoid kernel_main();\\n#include \"%s\"\\n' "
            "\"$m\" \"$ksrc\" > \"$kdir/$f\"\n"
            "  done\n"
            "  for spec in '0:UCK_CHLKC_UNPACK:2' '1:UCK_CHLKC_MATH:3' '2:UCK_CHLKC_PACK:4'; do\n"
            "    IFS=: read -r idx def proc <<< \"$spec\"\n"
            "    local dir=\"$kdir/trisc$idx\"\n"
            "    (\n"
            "      cd \"$dir\"\n"
            "      local args=(\"" +
            sfpi_gpp +
            "\" -O3 -std=c++17 -ftt-nttp -ftt-constinit -ftt-consteval -ftt-no-dyninit -flto=1 -flto-partition=one "
            "-ffast-math -fno-finite-math-only -fsigned-zeros -fno-associative-math -fno-exceptions -fno-rtti "
            "-fno-use-cxa-atexit -MMD -Wall -Werror -Wno-error=deprecated-declarations "
            "-Wno-error=multistatement-macros -Wno-error=parentheses -Wno-error=unused-but-set-variable "
            "-Wno-unused-variable -Wno-unused-function --param=min-pagesize=0 -mcpu=tt-wh-tensix -Winvalid-pch "
            "-Wno-error=invalid-pch -I. -I.. "
            "\"-I" +
            metal_root + "/\" \"-I" + metal_root + "/ttnn\" \"-I" + metal_root + "/ttnn/cpp\" \"-I" + metal_root +
            "/tt_metal/hw/inc\" \"-I" + metal_root + "/tt_metal/tt-llk/common\" \"-I" + metal_root +
            "/tt_metal/tt-llk/tools/include\" \"-I" + metal_root + "/tt_metal/hostdevcommon/api\" \"-I" + metal_root +
            "/tt_metal/api/\" \"-I" + std::string{sfpi_root} + "/include\" \"-I" + metal_root +
            "/tt_metal/hw/ckernels/wormhole_b0/metal/common\" \"-I" + metal_root +
            "/tt_metal/hw/ckernels/wormhole_b0/metal/llk_io\" \"-I" + metal_root +
            "/tt_metal/hw/inc/internal/tt-1xx\" \"-I" + metal_root +
            "/tt_metal/hw/inc/internal/tt-1xx/wormhole\" \"-I" + metal_root +
            "/tt_metal/hw/inc/internal/tt-1xx/wormhole/wormhole_b0_defines\" \"-I" + metal_root +
            "/tt_metal/hw/inc/internal/tt-1xx/wormhole/noc\" \"-I" + metal_root +
            "/tt_metal/tt-llk/tt_llk_wormhole_b0/common/inc\" \"-I" + metal_root +
            "/tt_metal/tt-llk/tt_llk_wormhole_b0/llk_lib\" \"-I" + metal_root +
            "/tt_metal/hw/ckernels/wormhole_b0/metal/llk_api\" \"-I" + metal_root +
            "/tt_metal/hw/ckernels/wormhole_b0/metal/llk_api/llk_sfpu\" "
            "-include \"$PDIR/pch.h\" -DIS_NOT_POW2_NUM_DRAM_BANKS=1 -DLOG_BASE_2_OF_NUM_L1_BANKS=6 "
            "-DNUM_DRAM_BANKS=12 -DNUM_L1_BANKS=64 -DPCIE_NOC_X=0 -DPCIE_NOC_Y=3 -DTENSIX_FIRMWARE -DLOCAL_MEM_EN=0 "
            "\"-DPROCESSOR_INDEX=$proc\" \"-D$def\" \"-DCOMPILE_FOR_TRISC=$idx\" -DPROGRAMMABLE_CORE_TYPE=0 "
            "-DARCH_WORMHOLE -DDISPATCH_MESSAGE_ADDR=4294836224 -DKERNEL_BUILD "
            "\"-DFULL_KERNEL_NAME=\\\"$kname/$variant/\\\"\")\n"
            "      if [[ -n \"$extra_def\" ]]; then args+=(\"$extra_def\"); fi\n"
            "      args+=(-c -o \"$dir/trisck.$$.$idx.tmp.o\" \"" +
            trisck +
            "\" -MF \"$dir/trisck.$$.$idx.tmp.d\")\n"
            "      ccache sloppiness=pch_defines,time_macros \"${args[@]}\"\n"
            "    ) &\n"
            "  done\n"
            "}\n"
            "compile_kernel add_2_tiles 1001 \"" +
            examples_dir +
            "/add_2_integers_in_compute/kernels/compute/add_2_tiles.cpp\" ''\n"
            "compile_kernel tiles_add 1002 \"" +
            examples_dir +
            "/eltwise_binary/kernels/compute/tiles_add.cpp\" ''\n"
            "compile_kernel eltwise_sfpu 1003 \"" +
            examples_dir +
            "/eltwise_sfpu/kernels/compute/eltwise_sfpu.cpp\" ''\n"
            "compile_kernel mm 1004 \"" +
            examples_dir +
            "/matmul/matmul_single_core/kernels/compute/mm.cpp\" '-DKERNEL_COMPILE_TIME_ARGS=4,4,4'\n"
            "compile_kernel sfpu_chain 1005 \"" +
            examples_dir +
            "/sfpu_eltwise_chain/kernels/compute/compute.cpp\" '-DKERNEL_COMPILE_TIME_ARGS=0,1,16'\n"
            "wait\n");

    const std::string ttkl{TTKL_BIN_PATH};
    const std::string cap_dir{space.Join("multi_cap")};
    const std::string out_file{space.Join("multi_out.txt")};
    const std::string err_file{space.Join("multi_err.txt")};
    const std::array<std::optional<llvm::StringRef>, 3> redirects{
        std::nullopt, std::optional<llvm::StringRef>{out_file}, std::optional<llvm::StringRef>{err_file}};

    ASSERT_EQ(
        llvm::sys::ExecuteAndWait(
            ttkl, {"tt-kernel-lint", "capture", "-o", cap_dir, "-q", "--", multi_jit_script}, std::nullopt, redirects),
        0)
        << ReadText(err_file);

    const llvm::json::Value manifest = llvm::cantFail(llvm::json::parse(ReadText(cap_dir + "/manifest.json")));
    const llvm::json::Object* manifest_obj{manifest.getAsObject()};
    ASSERT_NE(manifest_obj, nullptr);
    EXPECT_EQ(manifest_obj->getBoolean("ok"), true);
    EXPECT_EQ(manifest_obj->getString("capture_method"), "argv-shim");
    const llvm::json::Array* contexts{manifest_obj->getArray("contexts")};
    ASSERT_NE(contexts, nullptr);
    ASSERT_EQ(contexts->size(), 15U);
    for (const llvm::json::Value& entry : *contexts) {
        const llvm::json::Object* ctx_obj{entry.getAsObject()};
        ASSERT_NE(ctx_obj, nullptr);
        EXPECT_EQ(ctx_obj->getBoolean("ok"), true);
        EXPECT_FALSE(ctx_obj->getString("kernel_source").value_or("").empty());
    }

    const auto check{[&](const std::vector<llvm::StringRef>& selection) {
        WritePlainFile(out_file, "");
        std::vector<llvm::StringRef> arguments{"tt-kernel-lint", "check", "-o", cap_dir, "--format=json"};
        arguments.insert(arguments.end(), selection.begin(), selection.end());
        EXPECT_NE(llvm::sys::ExecuteAndWait(ttkl, arguments, std::nullopt, redirects), 2) << ReadText(err_file);
        return ReadText(out_file);
    }};
    EXPECT_EQ(llvm::StringRef{check({})}.count('\n'), 15U);
    const auto by_name{check({"--kernel=mm"})};
    EXPECT_EQ(llvm::StringRef{by_name}.count('\n'), 3U);
    EXPECT_EQ(llvm::StringRef{check({"mm.cpp"})}.count("\"kernel\":\"mm\""), 3U);
}

#endif

}  // namespace
}  // namespace tt::lint
