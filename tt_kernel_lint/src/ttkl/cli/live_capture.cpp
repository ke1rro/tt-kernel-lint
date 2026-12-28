#include "ttkl/cli/live_capture.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/ErrorOr.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/capture.hpp"
#include "ttkl/compilation_ctx.hpp"
#include "ttkl/jit_capture.hpp"
#include "ttkl/sfpi_toolchain.hpp"
#include "ttkl/target_profile.hpp"
#include "ttkl/translator.hpp"

#include "error_util.hpp"

namespace tt::lint {
namespace {

constexpr std::int64_t kManifestVersion{1};

[[nodiscard]] std::string JoinPath(llvm::StringRef base, llvm::StringRef child) {
    llvm::SmallString<256> path{base};
    llvm::sys::path::append(path, child);
    return std::string{path};
}

[[nodiscard]] std::string ResolvePath(llvm::StringRef path, llvm::StringRef base_dir) {
    llvm::SmallString<256> resolved;
    if (!llvm::sys::path::is_absolute(path) && !base_dir.empty()) {
        resolved = base_dir;
        llvm::sys::path::append(resolved, path);
    } else {
        resolved = path;
    }
    llvm::sys::path::remove_dots(resolved, /*remove_dot_dot=*/true);
    return std::string{resolved};
}

[[nodiscard]] std::string MakeAbsolutePath(llvm::StringRef path) {
    llvm::SmallString<256> abs{path};
    if (!llvm::sys::path::is_absolute(abs)) {
        if (const std::error_code ec{llvm::sys::fs::make_absolute(abs)}; ec) {
            abs = path;
        }
    }
    llvm::sys::path::remove_dots(abs, /*remove_dot_dot=*/true);
    while (abs.size() > 1 && llvm::sys::path::is_separator(abs.back())) {
        abs.pop_back();
    }
    return std::string{abs};
}

[[nodiscard]] llvm::Error RemoveIfPresent(llvm::StringRef path) {
    if (const std::error_code ec{llvm::sys::fs::remove(path, /*IgnoreNonExisting=*/true)}; ec) {
        return llvm::createStringError(ec, "cannot remove stale file '%s'", path.str().c_str());
    }
    return llvm::Error::success();
}

[[nodiscard]] bool IsNonEmptyRegularFile(llvm::StringRef path) {
    llvm::sys::fs::file_status st;
    if (llvm::sys::fs::status(path, st)) {
        return false;
    }
    return llvm::sys::fs::is_regular_file(st) && st.getSize() > 0;
}

[[nodiscard]] std::optional<std::string> ResolveIncludedFile(
    llvm::StringRef include_target,
    llvm::StringRef primary_dir,
    llvm::StringRef working_dir,
    std::span<const std::string> include_dirs) {
    if (include_target.empty()) {
        return std::nullopt;
    }
    if (llvm::sys::path::is_absolute(include_target)) {
        std::string abs{MakeAbsolutePath(include_target)};
        return IsNonEmptyRegularFile(abs) ? std::optional<std::string>{std::move(abs)} : std::nullopt;
    }
    for (const llvm::StringRef base : {primary_dir, working_dir}) {
        if (base.empty()) {
            continue;
        }
        std::string candidate{ResolvePath(include_target, base)};
        if (IsNonEmptyRegularFile(candidate)) {
            return candidate;
        }
    }
    for (const std::string& dir : include_dirs) {
        std::string candidate{ResolvePath(include_target, dir)};
        if (IsNonEmptyRegularFile(candidate)) {
            return candidate;
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::vector<std::string> NormalizeDedupArguments(std::span<const std::string> arguments) {
    std::vector<std::string> normalized;
    normalized.reserve(arguments.size());
    for (std::size_t index{0}; index < arguments.size(); ++index) {
        const llvm::StringRef arg{arguments[index]};
        if ((arg == "-o" || arg == "-MF") && index + 1 < arguments.size()) {
            ++index;
            continue;
        }
        normalized.push_back(arguments[index]);
    }
    return normalized;
}

[[nodiscard]] bool LoggerTypesAllowsBuildKernels(llvm::StringRef types) {
    llvm::StringRef rest{types};
    while (!rest.empty()) {
        auto [token, next] = rest.split(',');
        rest = next;
        const llvm::StringRef trimmed{token.trim()};
        if (trimmed.equals_insensitive("All") || trimmed.equals_insensitive("BuildKernels")) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::string_view GeneratedWrapperForRole(ThreadRole role) noexcept {
    switch (role) {
        case ThreadRole::kUnpack: return "chlkc_unpack.cpp";
        case ThreadRole::kMath: return "chlkc_math.cpp";
        case ThreadRole::kPack: return "chlkc_pack.cpp";
    }
    return {};
}

[[nodiscard]] bool ExpectsTtMetalGeneratedHeaders(const CompileCommand& command) {
    const llvm::StringRef dir_name{llvm::sys::path::filename(command.directory)};
    if (dir_name == "trisc0" || dir_name == "trisc1" || dir_name == "trisc2") {
        return true;
    }
    return std::any_of(
        command.arguments.begin(), command.arguments.end(), [](const std::string& arg) { return arg == "-I.."; });
}

[[nodiscard]] bool IsUnderDirectory(llvm::StringRef candidate, llvm::StringRef root) {
    if (root.empty()) {
        return false;
    }
    std::string norm_candidate{MakeAbsolutePath(candidate)};
    std::string norm_root{MakeAbsolutePath(root)};
    if (norm_candidate == norm_root) {
        return true;
    }
    if (!norm_root.ends_with('/')) {
        norm_root.push_back('/');
    }
    return llvm::StringRef{norm_candidate}.starts_with(norm_root);
}

[[nodiscard]] llvm::Expected<std::vector<CompileCommand>> ReadEventsJsonl(llvm::StringRef events_path) {
    if (!llvm::sys::fs::exists(events_path)) {
        return std::vector<CompileCommand>{};
    }
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer{llvm::MemoryBuffer::getFile(events_path)};
    if (!buffer) {
        return llvm::createStringError(buffer.getError(), "cannot read capture events '%s'", events_path.str().c_str());
    }

    std::vector<CompileCommand> commands;
    llvm::StringRef rest{(*buffer)->getBuffer()};
    std::size_t line_no{0};
    while (!rest.empty()) {
        ++line_no;
        auto [line, next] = rest.split('\n');
        rest = next;
        line = line.trim();
        if (line.empty()) {
            continue;
        }
        llvm::Expected<llvm::json::Value> parsed{llvm::json::parse(line)};
        if (!parsed) {
            return MakeError(
                "malformed JSONL event at '{0}:{1}': {2}", events_path, line_no, llvm::toString(parsed.takeError()));
        }
        const llvm::json::Object* obj{parsed->getAsObject()};
        if (obj == nullptr) {
            return MakeError("expected JSON object at '{0}:{1}'", events_path, line_no);
        }
        const std::optional<llvm::StringRef> directory{obj->getString("directory")};
        const std::optional<llvm::StringRef> file{obj->getString("file")};
        const llvm::json::Array* args_arr{obj->getArray("arguments")};
        if (!directory || !file || args_arr == nullptr) {
            return MakeError("incomplete capture event at '{0}:{1}'", events_path, line_no);
        }
        std::vector<std::string> arguments;
        arguments.reserve(args_arr->size());
        for (const llvm::json::Value& item : *args_arr) {
            const std::optional<llvm::StringRef> arg{item.getAsString()};
            if (!arg) {
                return MakeError("non-string argument in capture event at '{0}:{1}'", events_path, line_no);
            }
            arguments.emplace_back(*arg);
        }
        commands.push_back(CompileCommand{directory->str(), file->str(), std::move(arguments)});
    }
    return commands;
}

[[nodiscard]] std::vector<CompileCommand> DeduplicateCommands(std::vector<CompileCommand> commands) {
    using Key = std::tuple<std::string, std::string, std::vector<std::string>>;
    std::set<Key> seen;
    std::vector<CompileCommand> unique;
    unique.reserve(commands.size());
    for (CompileCommand& command : commands) {
        Key key{command.directory, command.source_file, NormalizeDedupArguments(command.arguments)};
        if (seen.insert(std::move(key)).second) {
            unique.push_back(std::move(command));
        }
    }
    return unique;
}

[[nodiscard]] llvm::Error WriteCompileCommandsJson(llvm::StringRef path, std::span<const CompileCommand> commands) {
    std::error_code ec;
    llvm::raw_fd_ostream out{path, ec, llvm::sys::fs::OF_Text};
    if (ec) {
        return llvm::createStringError(ec, "cannot write '%s'", path.str().c_str());
    }
    llvm::json::OStream json{out, /*IndentSize=*/2};
    json.array([&]() {
        for (const CompileCommand& command : commands) {
            json.object([&]() {
                json.attribute("directory", command.directory);
                json.attribute("file", command.source_file);
                json.attributeArray("arguments", [&]() {
                    for (const std::string& arg : command.arguments) {
                        json.value(arg);
                    }
                });
            });
        }
    });
    out << "\n";
    out.flush();
    if (out.has_error()) {
        return llvm::createStringError(out.error(), "failed writing '%s'", path.str().c_str());
    }
    return llvm::Error::success();
}

[[nodiscard]] llvm::Error WriteManifestJson(
    const LiveCaptureResult& result, std::span<const std::string> child_command) {
    std::error_code ec;
    llvm::raw_fd_ostream out{result.manifest_path, ec, llvm::sys::fs::OF_Text};
    if (ec) {
        return llvm::createStringError(ec, "cannot write '%s'", result.manifest_path.c_str());
    }
    llvm::json::OStream json{out, /*IndentSize=*/2};
    json.object([&]() {
        json.attribute("version", kManifestVersion);
        json.attribute("capture_method", llvm::StringRef{CaptureMethodName(result.method)});
        json.attribute("child_exit_code", static_cast<std::int64_t>(result.child_exit_code));
        json.attribute("ok", result.verification.ok());
        json.attribute("capture_dir", result.capture_dir);
        json.attribute("cache_dir", result.cache_dir);
        json.attribute("jit_log", result.jit_log_path);
        json.attribute("compile_commands", result.compile_commands_path);
        json.attributeArray("command", [&]() {
            for (const std::string& arg : child_command) {
                json.value(arg);
            }
        });
        json.attribute("skipped_commands", static_cast<std::int64_t>(result.verification.skipped_commands));
        json.attributeArray("contexts", [&]() {
            for (const ContextVerification& ctx : result.verification.contexts) {
                json.object([&]() {
                    json.attribute("kernel", ctx.kernel.name);
                    json.attribute("variant", ctx.kernel.variant);
                    json.attribute("role", llvm::StringRef{ThreadRoleName(ctx.kernel.role)});
                    json.attribute("directory", ctx.directory);
                    json.attribute("source_file", ctx.source_file);
                    if (!ctx.kernel_source.empty()) {
                        json.attribute("kernel_source", ctx.kernel_source);
                    }
                    json.attribute("ok", ctx.ok());
                    json.attributeArray("missing_files", [&]() {
                        for (const std::string& missing : ctx.missing_files) {
                            json.value(missing);
                        }
                    });
                    if (!ctx.translation_error.empty()) {
                        json.attribute("translation_error", ctx.translation_error);
                    }
                });
            }
        });
        json.attributeArray("warnings", [&]() {
            for (const std::string& warning : result.verification.warnings) {
                json.value(warning);
            }
        });
        json.attributeArray("errors", [&]() {
            for (const std::string& error : result.verification.errors) {
                json.value(error);
            }
        });
    });
    out << "\n";
    out.flush();
    if (out.has_error()) {
        return llvm::createStringError(out.error(), "failed writing '%s'", result.manifest_path.c_str());
    }
    return llvm::Error::success();
}

[[nodiscard]] std::vector<std::string> BuildChildEnvironment(
    llvm::StringRef cache_dir, llvm::StringRef shim_dir, llvm::StringRef events_path) {
    std::map<std::string, std::string> env_map;
    if (::environ != nullptr) {
        for (char** entry = ::environ; *entry != nullptr; ++entry) {
            const llvm::StringRef pair{*entry};
            const auto [key, value] = pair.split('=');
            env_map[key.str()] = value.str();
        }
    }

    const std::string original_path{env_map.contains("PATH") ? env_map["PATH"] : std::string{}};
    env_map["TT_METAL_CACHE"] = cache_dir.str();
    env_map["TT_METAL_FORCE_JIT_COMPILE"] = "1";
    env_map["TT_METAL_LOG_KERNELS_COMPILE_COMMANDS"] = "1";
    env_map["TT_LOGGER_LEVEL"] = "info";
    if (const auto types_it = env_map.find("TT_LOGGER_TYPES");
        types_it != env_map.end() && !types_it->second.empty() && !LoggerTypesAllowsBuildKernels(types_it->second)) {
        types_it->second += ",BuildKernels";
    }
    env_map.erase("TT_LOGGER_FILE");
    env_map["TT_METAL_CCACHE_KERNEL_SUPPORT"] = "1";
    env_map["TTKL_CAPTURE_EVENTS"] = events_path.str();
    env_map["TTKL_ORIGINAL_PATH"] = original_path;
    env_map["PATH"] = original_path.empty() ? shim_dir.str() : (shim_dir.str() + ":" + original_path);
    env_map.erase("TT_METAL_JIT_SERVER_ENABLE");
    env_map.erase("CCACHE_DISABLE");

    std::vector<std::string> flat;
    flat.reserve(env_map.size());
    for (const auto& [key, value] : env_map) {
        flat.push_back(key + "=" + value);
    }
    return flat;
}

[[nodiscard]] llvm::Expected<int> SpawnAndTeeChild(
    const std::vector<std::string>& command,
    const std::vector<std::string>& environment,
    llvm::StringRef jit_log_path,
    bool tee_to_terminal,
    llvm::raw_ostream& child_output) {
    std::error_code log_ec;
    llvm::raw_fd_ostream log_stream{jit_log_path, log_ec, llvm::sys::fs::OF_None};
    if (log_ec) {
        return llvm::createStringError(log_ec, "cannot open '%s' for writing", jit_log_path.str().c_str());
    }

    std::array<int, 2> pipe_fds{-1, -1};
    if (::pipe(pipe_fds.data()) != 0) {
        return llvm::createStringError(
            std::error_code{errno, std::generic_category()}, "cannot create pipe for child process");
    }
    ::fcntl(pipe_fds[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(pipe_fds[1], F_SETFD, FD_CLOEXEC);

    posix_spawn_file_actions_t actions;
    if (const int rc = ::posix_spawn_file_actions_init(&actions); rc != 0) {
        ::close(pipe_fds[0]);
        ::close(pipe_fds[1]);
        return llvm::createStringError(std::error_code{rc, std::generic_category()}, "posix_spawn_file_actions_init");
    }
    ::posix_spawn_file_actions_adddup2(&actions, pipe_fds[1], STDOUT_FILENO);
    ::posix_spawn_file_actions_adddup2(&actions, pipe_fds[1], STDERR_FILENO);
    ::posix_spawn_file_actions_addclose(&actions, pipe_fds[0]);
    ::posix_spawn_file_actions_addclose(&actions, pipe_fds[1]);

    std::vector<char*> argv;
    argv.reserve(command.size() + 1U);
    for (const std::string& arg : command) {
        argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);

    std::vector<char*> envp;
    envp.reserve(environment.size() + 1U);
    for (const std::string& entry : environment) {
        envp.push_back(const_cast<char*>(entry.c_str()));
    }
    envp.push_back(nullptr);

    pid_t pid{0};
    const int spawn_rc{::posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), envp.data())};
    ::posix_spawn_file_actions_destroy(&actions);
    ::close(pipe_fds[1]);

    if (spawn_rc != 0) {
        ::close(pipe_fds[0]);
        return llvm::createStringError(
            std::error_code{spawn_rc, std::generic_category()}, "failed to launch '%s'", command.front().c_str());
    }

    std::array<char, 4096> buffer{};
    while (true) {
        const ssize_t count{::read(pipe_fds[0], buffer.data(), buffer.size())};
        if (count > 0) {
            const llvm::StringRef chunk{buffer.data(), static_cast<std::size_t>(count)};
            log_stream << chunk;
            if (tee_to_terminal) {
                child_output << chunk;
                child_output.flush();
            }
            continue;
        }
        if (count == 0) {
            break;
        }
        if (errno != EINTR) {
            break;
        }
    }
    ::close(pipe_fds[0]);
    log_stream.flush();

    int status{0};
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return llvm::createStringError(
                std::error_code{errno, std::generic_category()}, "waitpid failed for '%s'", command.front().c_str());
        }
    }

    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return 1;
}

class ShimDirectoryGuard {
    std::string path_;

public:
    explicit ShimDirectoryGuard(std::string path) : path_(std::move(path)) {}
    ShimDirectoryGuard(const ShimDirectoryGuard&) = delete;
    ShimDirectoryGuard(ShimDirectoryGuard&&) = delete;
    ShimDirectoryGuard& operator=(const ShimDirectoryGuard&) = delete;
    ShimDirectoryGuard& operator=(ShimDirectoryGuard&&) = delete;
    ~ShimDirectoryGuard() {
        if (!path_.empty()) {
            const std::error_code ec{llvm::sys::fs::remove_directories(path_)};
            static_cast<void>(ec);
        }
    }
};

}  // namespace

bool CaptureVerification::ok() const noexcept {
    if (!errors.empty() || contexts.empty()) {
        return false;
    }
    return std::all_of(contexts.begin(), contexts.end(), [](const ContextVerification& ctx) { return ctx.ok(); });
}

std::optional<std::string> FindCaptureShim(llvm::StringRef argv0) {
    const std::string self{
        llvm::sys::fs::getMainExecutable(argv0.str().c_str(), reinterpret_cast<void*>(&FindCaptureShim))};
    if (!self.empty()) {
        std::string beside{JoinPath(llvm::sys::path::parent_path(self), kCaptureShimName)};
        if (llvm::sys::fs::can_execute(beside)) {
            return beside;
        }
    }
    if (llvm::ErrorOr<std::string> on_path = llvm::sys::findProgramByName(kCaptureShimName)) {
        return *on_path;
    }
    return std::nullopt;
}

CaptureVerification VerifyCapture(
    llvm::StringRef capture_dir,
    llvm::StringRef compile_commands_path,
    llvm::StringRef jit_log_path,
    bool verify_translation) {
    CaptureVerification verification;
    llvm::Expected<CaptureResult> loaded{LoadCapture(CaptureFormat::kCompileCommands, compile_commands_path, {})};
    if (!loaded) {
        verification.errors.push_back(llvm::toString(loaded.takeError()));
        return verification;
    }

    verification.skipped_commands = loaded->skipped;
    verification.errors.insert(verification.errors.end(), loaded->errors.begin(), loaded->errors.end());

    if (loaded->contexts.empty()) {
        verification.errors.emplace_back("no compute kernel compilation contexts were captured");
        return verification;
    }

    if (!jit_log_path.empty() && llvm::sys::fs::exists(jit_log_path)) {
        if (llvm::Expected<CaptureResult> from_log = LoadCapture(CaptureFormat::kJitLog, jit_log_path, {})) {
            if (!from_log->contexts.empty() && from_log->contexts.size() != loaded->contexts.size()) {
                verification.warnings.push_back(
                    llvm::formatv(
                        "captured {0} compute context(s) in compile_commands.json, but jit.log listed {1}",
                        loaded->contexts.size(),
                        from_log->contexts.size())
                        .str());
            }
        } else {
            verification.warnings.push_back(
                llvm::formatv("could not cross-check jit.log: {0}", llvm::toString(from_log.takeError())).str());
        }
    }

    std::map<std::pair<std::string, std::string>, std::set<ThreadRole>> roles_by_kernel;
    std::map<std::string, SfpiToolchain, std::less<>> toolchains;
    std::set<std::string, std::less<>> rejected_toolchains;

    for (const Context& context : loaded->contexts) {
        const KernelId& kernel{context.kernel()};
        const CompileCommand& cmd{context.command()};
        roles_by_kernel[{kernel.name, kernel.variant}].insert(kernel.role);

        ContextVerification ctx_result{kernel, cmd.directory, cmd.source_file, {}, {}, {}};
        std::set<std::string> missing;
        std::vector<std::string> include_dirs;
        std::vector<std::string> forced_headers;

        if (!llvm::sys::fs::is_directory(cmd.directory)) {
            missing.insert(cmd.directory);
        }

        const std::string resolved_source{ResolvePath(cmd.source_file, cmd.directory)};
        if (resolved_source.empty() || !IsNonEmptyRegularFile(resolved_source)) {
            missing.insert(resolved_source.empty() ? cmd.source_file : resolved_source);
        }

        for (std::size_t index{0}; index < cmd.arguments.size(); ++index) {
            const llvm::StringRef arg{cmd.arguments[index]};
            if (arg == "-include" && index + 1 < cmd.arguments.size()) {
                forced_headers.emplace_back(cmd.arguments[++index]);
            } else if (arg.starts_with("-include") && arg.size() > 8U) {
                forced_headers.emplace_back(arg.drop_front(8));
            } else if ((arg == "-I" || arg == "-isystem" || arg == "-iquote") && index + 1 < cmd.arguments.size()) {
                std::string inc_dir{ResolvePath(cmd.arguments[++index], cmd.directory)};
                if (IsUnderDirectory(inc_dir, capture_dir) && !llvm::sys::fs::is_directory(inc_dir)) {
                    missing.insert(inc_dir);
                }
                include_dirs.push_back(std::move(inc_dir));
            } else if (arg.starts_with("-I") && arg.size() > 2U) {
                std::string inc_dir{ResolvePath(arg.drop_front(2), cmd.directory)};
                if (IsUnderDirectory(inc_dir, capture_dir) && !llvm::sys::fs::is_directory(inc_dir)) {
                    missing.insert(inc_dir);
                }
                include_dirs.push_back(std::move(inc_dir));
            } else if (arg.starts_with("-isystem") && arg.size() > 8U) {
                std::string inc_dir{ResolvePath(arg.drop_front(8), cmd.directory)};
                if (IsUnderDirectory(inc_dir, capture_dir) && !llvm::sys::fs::is_directory(inc_dir)) {
                    missing.insert(inc_dir);
                }
                include_dirs.push_back(std::move(inc_dir));
            } else if (arg.starts_with("-iquote") && arg.size() > 7U) {
                std::string inc_dir{ResolvePath(arg.drop_front(7), cmd.directory)};
                if (IsUnderDirectory(inc_dir, capture_dir) && !llvm::sys::fs::is_directory(inc_dir)) {
                    missing.insert(inc_dir);
                }
                include_dirs.push_back(std::move(inc_dir));
            }
        }

        for (const auto& header : forced_headers) {
            if (!ResolveIncludedFile(header, cmd.directory, cmd.directory, include_dirs)) {
                missing.insert(ResolvePath(header, cmd.directory));
            }
        }

        if (ExpectsTtMetalGeneratedHeaders(cmd)) {
            const std::string kernel_root{llvm::sys::path::parent_path(cmd.directory).str()};
            const std::array<std::string_view, 3> required_generated{
                "defines_generated.h",
                "chlkc_descriptors.h",
                GeneratedWrapperForRole(kernel.role),
            };
            for (const std::string_view name : required_generated) {
                if (name.empty()) {
                    continue;
                }
                const std::string generated_path{JoinPath(kernel_root, name)};
                if (!IsNonEmptyRegularFile(generated_path)) {
                    missing.insert(generated_path);
                }
            }

            if (const std::optional<TriscWrapperInfo> wrapper{InspectTriscWrapper(context)}) {
                for (const std::string& included : wrapper->prolog_includes) {
                    if (!ResolveIncludedFile(included, kernel_root, cmd.directory, include_dirs)) {
                        missing.insert(ResolvePath(included, kernel_root));
                    }
                }
                if (!wrapper->kernel_source.empty()) {
                    if (const std::optional<std::string> resolved_kernel{
                            ResolveIncludedFile(wrapper->kernel_source, kernel_root, cmd.directory, include_dirs)}) {
                        ctx_result.kernel_source = *resolved_kernel;
                    } else {
                        missing.insert(ResolvePath(wrapper->kernel_source, kernel_root));
                    }
                }
            }
        }

        ctx_result.missing_files.assign(missing.begin(), missing.end());

        if (verify_translation) {
            llvm::Expected<std::string_view> compiler{FindSfpiCompiler(cmd)};
            if (!compiler) {
                ctx_result.translation_error = llvm::toString(compiler.takeError());
            } else {
                const auto& profile{SfpiProfileFor(cmd)};
                const auto toolchain_key{std::string{profile.name} + " " + std::string{*compiler}};
                auto found = toolchains.find(toolchain_key);
                if (found == toolchains.end() && !rejected_toolchains.contains(toolchain_key)) {
                    llvm::Expected<SfpiToolchain> opened{
                        SfpiToolchain::OpenForCompiler(*compiler, profile, *llvm::vfs::getRealFileSystem())};
                    if (!opened) {
                        rejected_toolchains.emplace(toolchain_key);
                        ctx_result.translation_error = llvm::toString(opened.takeError());
                    } else {
                        found = toolchains.emplace(toolchain_key, std::move(*opened)).first;
                    }
                } else if (rejected_toolchains.contains(toolchain_key)) {
                    ctx_result.translation_error =
                        llvm::formatv("the SFPI toolchain of '{0}' was rejected above", *compiler).str();
                }

                if (found != toolchains.end()) {
                    if (llvm::Expected<TranslationResult> translated = TranslateSfpiCommand(context, found->second);
                        !translated) {
                        ctx_result.translation_error = llvm::toString(translated.takeError());
                    }
                }
            }
        }

        verification.contexts.push_back(std::move(ctx_result));
    }

    for (const auto& [kernel_key, roles] : roles_by_kernel) {
        std::vector<std::string_view> missing_roles;
        for (const ThreadRole role : {ThreadRole::kUnpack, ThreadRole::kMath, ThreadRole::kPack}) {
            if (!roles.contains(role)) {
                missing_roles.push_back(ThreadRoleName(role));
            }
        }
        if (!missing_roles.empty()) {
            const std::string kernel_label{
                kernel_key.second.empty() ? kernel_key.first : (kernel_key.first + "/" + kernel_key.second)};
            verification.warnings.push_back(
                llvm::formatv(
                    "kernel '{0}' is missing TRISC role(s): {1}", kernel_label, llvm::join(missing_roles, ", "))
                    .str());
        }
    }

    return verification;
}

llvm::Expected<LiveCaptureResult> RunLiveCapture(
    const LiveCaptureOptions& options, llvm::raw_ostream& child_output, llvm::raw_ostream& status_err) {
    if (options.command.empty()) {
        return MakeError("capture requires a command after '--'");
    }
    if (options.output_dir.empty()) {
        return MakeError("capture output directory must not be empty");
    }

    const std::string capture_dir{MakeAbsolutePath(options.output_dir)};
    const std::string cache_dir{JoinPath(capture_dir, "cache")};
    const std::string shim_dir{JoinPath(capture_dir, ".shim")};
    const std::string events_path{JoinPath(capture_dir, "events.jsonl")};
    const std::string jit_log_path{JoinPath(capture_dir, "jit.log")};
    const std::string compile_commands_path{JoinPath(capture_dir, "compile_commands.json")};
    const std::string manifest_path{JoinPath(capture_dir, "manifest.json")};

    if (llvm::sys::fs::exists(cache_dir) && !llvm::sys::fs::exists(jit_log_path)) {
        return MakeError("'{0}' exists, but is not from an earlier capture; choose another directory", cache_dir);
    }
    if (const std::error_code ec = llvm::sys::fs::remove_directories(cache_dir)) {
        return llvm::createStringError(ec, "cannot clear stale capture cache directory '%s'", cache_dir.c_str());
    }
    if (const std::error_code ec = llvm::sys::fs::create_directories(cache_dir)) {
        return llvm::createStringError(ec, "cannot create capture cache directory '%s'", cache_dir.c_str());
    }
    if (const std::error_code ec = llvm::sys::fs::create_directories(shim_dir)) {
        return llvm::createStringError(ec, "cannot create shim directory '%s'", shim_dir.c_str());
    }
    const ShimDirectoryGuard shim_cleanup{shim_dir};

    const std::string shim_link{JoinPath(shim_dir, "ccache")};
    for (const llvm::StringRef stale :
         {llvm::StringRef{events_path},
          llvm::StringRef{jit_log_path},
          llvm::StringRef{compile_commands_path},
          llvm::StringRef{manifest_path},
          llvm::StringRef{shim_link}}) {
        if (llvm::Error remove_err = RemoveIfPresent(stale)) {
            return std::move(remove_err);
        }
    }
    if (!options.shim_executable.empty()) {
        const std::string shim_abs{MakeAbsolutePath(options.shim_executable)};
        if (!llvm::sys::fs::can_execute(shim_abs)) {
            return MakeError("capture shim '{0}' is not executable", options.shim_executable);
        }
        if (::symlink(shim_abs.c_str(), shim_link.c_str()) != 0) {
            return llvm::createStringError(
                std::error_code{errno, std::generic_category()},
                "cannot create ccache shim symlink '%s'",
                shim_link.c_str());
        }
    } else {
        status_err << "warning: ttkl-capture-shim not found; falling back to jit.log parsing\n";
    }

    const std::vector<std::string> child_env{BuildChildEnvironment(cache_dir, shim_dir, events_path)};
    llvm::Expected<int> exit_code{
        SpawnAndTeeChild(options.command, child_env, jit_log_path, options.tee_to_terminal, child_output)};
    if (!exit_code) {
        return exit_code.takeError();
    }

    LiveCaptureResult result;
    result.capture_dir = capture_dir;
    result.cache_dir = cache_dir;
    result.jit_log_path = jit_log_path;
    result.compile_commands_path = compile_commands_path;
    result.manifest_path = manifest_path;
    result.child_exit_code = *exit_code;

    llvm::Expected<std::vector<CompileCommand>> commands{ReadEventsJsonl(events_path)};
    if (!commands) {
        return commands.takeError();
    }

    std::vector<std::string> extra_warnings;
    if (!commands->empty()) {
        result.method = CaptureMethod::kArgvShim;
    } else {
        result.method = CaptureMethod::kJitLogFallback;
        llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> log_buf{llvm::MemoryBuffer::getFile(jit_log_path)};
        if (log_buf) {
            llvm::Expected<std::vector<CompileCommand>> parsed_log{ParseJitBuildLog((*log_buf)->getBuffer())};
            if (!parsed_log) {
                return parsed_log.takeError();
            }
            commands = std::move(*parsed_log);
            if (!commands->empty() && !options.shim_executable.empty()) {
                extra_warnings.emplace_back(
                    "argv shim recorded 0 commands (child likely unset TT_METAL_CCACHE_KERNEL_SUPPORT); "
                    "fell back to jit.log");
            }
        }
    }

    const std::vector<CompileCommand> deduplicated{DeduplicateCommands(std::move(*commands))};
    if (llvm::Error write_err = WriteCompileCommandsJson(compile_commands_path, deduplicated)) {
        return std::move(write_err);
    }

    result.verification = VerifyCapture(capture_dir, compile_commands_path, jit_log_path, options.verify_translation);
    result.verification.warnings.insert(
        result.verification.warnings.begin(), extra_warnings.begin(), extra_warnings.end());

    if (llvm::Error manifest_err = WriteManifestJson(result, options.command)) {
        return std::move(manifest_err);
    }

    return result;
}

}  // namespace tt::lint
