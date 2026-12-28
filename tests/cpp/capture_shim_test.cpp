#include <cstddef>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

namespace tt::lint {
namespace {

class TempDir {
    llvm::SmallString<256> path_;

public:
    TempDir() { EXPECT_FALSE(llvm::sys::fs::createUniqueDirectory("ttkl-shim-test", path_)); }

    TempDir(const TempDir&) = delete;
    TempDir(TempDir&&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    TempDir& operator=(TempDir&&) = delete;
    ~TempDir() {
        if (!path_.empty()) {
            EXPECT_FALSE(llvm::sys::fs::remove_directories(path_));
        }
    }

    [[nodiscard]] std::string Join(llvm::StringRef child) const {
        llvm::SmallString<256> full{path_};
        llvm::sys::path::append(full, child);
        return std::string{full};
    }

    [[nodiscard]] llvm::StringRef path() const noexcept { return path_; }
};

void WriteExecutable(const std::string& path, std::string_view script) {
    std::error_code ec;
    llvm::raw_fd_ostream out{path, ec};
    ASSERT_FALSE(ec) << ec.message();
    out << script;
    out.close();
    ASSERT_FALSE(llvm::sys::fs::setPermissions(path, llvm::sys::fs::all_exe | llvm::sys::fs::all_read));
}

[[nodiscard]] std::string ReadFileText(const std::string& path) {
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buf{llvm::MemoryBuffer::getFile(path)};
    return buf ? std::string{(*buf)->getBuffer()} : std::string{};
}

[[nodiscard]] std::vector<llvm::json::Value> ParseJsonLines(std::string_view text) {
    std::vector<llvm::json::Value> values;
    llvm::StringRef rest{text};
    while (!rest.empty()) {
        auto [line, next] = rest.split('\n');
        rest = next;
        if (line.empty()) {
            continue;
        }
        values.push_back(llvm::cantFail(llvm::json::parse(line)));
    }
    return values;
}

TEST(CaptureShimTest, CapturesVerbatimArgvWithSpacesAndQuotesAndSkipsNonCompileActions) {
    const TempDir dir;
    const std::string mock_gpp{dir.Join("riscv-tt-elf-g++")};
    const std::string gpp_log{dir.Join("gpp_invocations.txt")};
    WriteExecutable(
        mock_gpp,
        "#!/bin/sh\n"
        "printf '%s\\n' \"$*\" >> \"" +
            gpp_log + "\"\nexit 0\n");

    const std::string events_path{dir.Join("events.jsonl")};
    const std::string events_env{"TTKL_CAPTURE_EVENTS=" + events_path};
    const std::vector<llvm::StringRef> env{
        events_env,
        "PATH=/usr/bin:/bin",
    };

    const std::string shim_path{TTKL_CAPTURE_SHIM_PATH};
    std::string err_msg;

    const int rc_compile{llvm::sys::ExecuteAndWait(
        shim_path,
        {"ccache",
         "sloppiness=pch_defines,time_macros",
         mock_gpp,
         "-O3",
         "-I/path with spaces/inc",
         "-DFULL_KERNEL_NAME=\"add compute/42/\"",
         "-DCOMPILE_FOR_TRISC=1",
         "-DKERNEL_BUILD",
         "-c",
         "-o",
         dir.Join("trisck.o"),
         "/repo/trisck.cc"},
        llvm::ArrayRef<llvm::StringRef>{env},
        {},
        0,
        0,
        &err_msg)};
    ASSERT_EQ(rc_compile, 0) << err_msg;

    const int rc_version{llvm::sys::ExecuteAndWait(
        shim_path,
        {"ccache", "sloppiness=pch_defines,time_macros", mock_gpp, "--version"},
        llvm::ArrayRef<llvm::StringRef>{env})};
    ASSERT_EQ(rc_version, 0);

    const int rc_pch{llvm::sys::ExecuteAndWait(
        shim_path,
        {"ccache", "sloppiness=pch_defines,time_macros", mock_gpp, "-x", "c++-header", "-c", "pch.h", "-o", "pch.gch"},
        llvm::ArrayRef<llvm::StringRef>{env})};
    ASSERT_EQ(rc_pch, 0);

    const int rc_link{llvm::sys::ExecuteAndWait(
        shim_path,
        {"ccache", "sloppiness=pch_defines,time_macros", mock_gpp, "-O3", "trisck.o", "-o", "trisc1.elf"},
        llvm::ArrayRef<llvm::StringRef>{env})};
    ASSERT_EQ(rc_link, 0);

    const std::vector<llvm::json::Value> records = ParseJsonLines(ReadFileText(events_path));
    ASSERT_EQ(records.size(), 1U);

    const llvm::json::Object* obj{records[0].getAsObject()};
    ASSERT_NE(obj, nullptr);
    EXPECT_FALSE(obj->getString("directory").value_or("").empty());
    EXPECT_EQ(obj->getString("file"), "/repo/trisck.cc");

    const llvm::json::Array* args{obj->getArray("arguments")};
    ASSERT_NE(args, nullptr);
    ASSERT_EQ(args->size(), 10U);
    EXPECT_EQ((*args)[0].getAsString(), mock_gpp);
    EXPECT_EQ((*args)[2].getAsString(), "-I/path with spaces/inc");
    EXPECT_EQ((*args)[3].getAsString(), "-DFULL_KERNEL_NAME=\"add compute/42/\"");

    const std::string gpp_ran{ReadFileText(gpp_log)};
    EXPECT_NE(gpp_ran.find("--version"), std::string::npos);
    EXPECT_NE(gpp_ran.find("trisc1.elf"), std::string::npos);
}

TEST(CaptureShimTest, HandlesConcurrentParallelWritesAndNonSfpiFallback) {
    const TempDir dir;
    const std::string mock_gpp{dir.Join("riscv-tt-elf-g++")};
    WriteExecutable(mock_gpp, "#!/bin/sh\nexit 0\n");

    const std::string real_ccache_dir{dir.Join("real_bin")};
    ASSERT_FALSE(llvm::sys::fs::create_directories(real_ccache_dir));
    const std::string real_ccache_log{dir.Join("real_ccache.txt")};
    WriteExecutable(
        real_ccache_dir + "/ccache", "#!/bin/sh\nprintf '%s\\n' \"$*\" > \"" + real_ccache_log + "\"\nexit 0\n");

    const std::string events_path{dir.Join("events.jsonl")};
    const std::string shim_path{TTKL_CAPTURE_SHIM_PATH};

    constexpr int kWorkers{8};
    std::vector<pid_t> pids;
    pids.reserve(kWorkers);
    for (int worker{0}; worker < kWorkers; ++worker) {
        const pid_t pid{::fork()};
        ASSERT_GE(pid, 0);
        if (pid == 0) {
            ::setenv("TTKL_CAPTURE_EVENTS", events_path.c_str(), 1);
            const std::string define{"-DFULL_KERNEL_NAME=\"k" + std::to_string(worker) + "/0/\""};
            const std::string obj{dir.Join("k" + std::to_string(worker) + ".o")};
            std::vector<std::string> owned{
                "ccache",
                "sloppiness=pch_defines",
                mock_gpp,
                "-DCOMPILE_FOR_TRISC=1",
                "-DKERNEL_BUILD",
                define,
                "-c",
                "-o",
                obj,
                "/repo/trisck.cc"};
            std::vector<char*> argv;
            argv.reserve(owned.size() + 1U);
            for (std::string& item : owned) {
                argv.push_back(item.data());
            }
            argv.push_back(nullptr);
            ::execv(shim_path.c_str(), argv.data());
            ::_exit(127);
        }
        pids.push_back(pid);
    }

    for (const pid_t pid : pids) {
        int status{0};
        ASSERT_EQ(::waitpid(pid, &status, 0), pid);
        EXPECT_TRUE(WIFEXITED(status));
        EXPECT_EQ(WEXITSTATUS(status), 0);
    }

    const std::vector<llvm::json::Value> records = ParseJsonLines(ReadFileText(events_path));
    ASSERT_EQ(records.size(), static_cast<std::size_t>(kWorkers));

    const std::string events_env{"TTKL_CAPTURE_EVENTS=" + events_path};
    const std::string orig_path_env{"TTKL_ORIGINAL_PATH=" + real_ccache_dir + ":/usr/bin:/bin"};
    const std::vector<llvm::StringRef> fallback_env{
        events_env,
        orig_path_env,
        "PATH=/usr/bin:/bin",
    };
    const int rc_host{llvm::sys::ExecuteAndWait(
        shim_path,
        {"ccache", "clang++", "-c", "host.cpp", "-o", "host.o"},
        llvm::ArrayRef<llvm::StringRef>{fallback_env})};
    ASSERT_EQ(rc_host, 0);
    EXPECT_NE(ReadFileText(real_ccache_log).find("clang++ -c host.cpp"), std::string::npos);
    EXPECT_EQ(ParseJsonLines(ReadFileText(events_path)).size(), static_cast<std::size_t>(kWorkers));
}

}  // namespace
}  // namespace tt::lint
