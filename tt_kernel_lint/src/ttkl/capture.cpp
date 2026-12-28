#include "ttkl/capture.hpp"

#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "clang/Tooling/CompilationDatabase.h"
#include "clang/Tooling/JSONCompilationDatabase.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/ErrorOr.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"

#include "ttkl/jit_capture.hpp"

#include "error_util.hpp"

namespace tt::lint {
namespace {

constexpr llvm::StringRef kCompileCommandsFilename{"compile_commands.json"};

[[nodiscard]] std::string NormalizePath(llvm::StringRef path, llvm::StringRef base_directory) {
    llvm::SmallString<256> normalized;
    if (!llvm::sys::path::is_absolute(path) && !base_directory.empty()) {
        normalized = base_directory;
        llvm::sys::path::append(normalized, path);
    } else {
        normalized = path;
    }
    llvm::sys::path::remove_dots(normalized, /*remove_dot_dot=*/true);
    while (normalized.size() > 1 && llvm::sys::path::is_separator(normalized.back())) {
        normalized.pop_back();
    }
    return std::string{normalized};
}

[[nodiscard]] bool MatchesRelativeSuffix(llvm::StringRef normalized_candidate, llvm::StringRef raw_filter) {
    if (llvm::sys::path::is_absolute(raw_filter)) {
        return false;
    }
    llvm::SmallString<256> normalized_filter{raw_filter};
    llvm::sys::path::remove_dots(normalized_filter, /*remove_dot_dot=*/true);
    while (normalized_filter.size() > 1 && llvm::sys::path::is_separator(normalized_filter.back())) {
        normalized_filter.pop_back();
    }
    if (normalized_filter.empty() || normalized_filter == ".") {
        return false;
    }
    if (*llvm::sys::path::begin(normalized_filter) == "..") {
        return false;
    }

    auto candidate_it = llvm::sys::path::rbegin(normalized_candidate);
    const auto candidate_end = llvm::sys::path::rend(normalized_candidate);
    auto filter_it = llvm::sys::path::rbegin(normalized_filter);
    const auto filter_end = llvm::sys::path::rend(normalized_filter);

    while (filter_it != filter_end) {
        if (candidate_it == candidate_end || *candidate_it != *filter_it) {
            return false;
        }
        ++candidate_it;
        ++filter_it;
    }
    return true;
}

[[nodiscard]] llvm::Expected<std::vector<CompileCommand>> ReadJitLogCommands(llvm::StringRef path) {
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> log{llvm::MemoryBuffer::getFile(path)};
    if (!log) {
        return llvm::createStringError(log.getError(), "cannot open capture log '%s'", path.str().c_str());
    }
    return ParseJitBuildLog((*log)->getBuffer());
}

[[nodiscard]] std::string_view WrapperFilenameForRole(ThreadRole role) noexcept {
    switch (role) {
        case ThreadRole::kUnpack: return "chlkc_unpack.cpp";
        case ThreadRole::kMath: return "chlkc_math.cpp";
        case ThreadRole::kPack: return "chlkc_pack.cpp";
    }
    return {};
}

[[nodiscard]] bool HasTtMetalWrapperLayout(const CompileCommand& command) {
    const llvm::StringRef dir_name{llvm::sys::path::filename(command.directory)};
    if (dir_name == "trisc0" || dir_name == "trisc1" || dir_name == "trisc2") {
        return true;
    }
    return std::any_of(
        command.arguments.begin(), command.arguments.end(), [](const std::string& arg) { return arg == "-I.."; });
}

[[nodiscard]] std::optional<llvm::StringRef> ParseQuotedInclude(llvm::StringRef line) {
    llvm::StringRef rest{line.trim()};
    if (!rest.consume_front("#")) {
        return std::nullopt;
    }
    rest = rest.ltrim();
    if (!rest.consume_front("include")) {
        return std::nullopt;
    }
    if (rest.empty() || (rest.front() != ' ' && rest.front() != '\t' && rest.front() != '"')) {
        return std::nullopt;
    }
    rest = rest.ltrim();
    if (!rest.consume_front("\"")) {
        return std::nullopt;
    }
    const std::size_t close_quote{rest.find('"')};
    if (close_quote == llvm::StringRef::npos || close_quote == 0) {
        return std::nullopt;
    }
    return rest.take_front(close_quote);
}

[[nodiscard]] bool IsSourceExtension(llvm::StringRef path) {
    const llvm::StringRef ext{llvm::sys::path::extension(path)};
    return ext == ".cpp" || ext == ".cc" || ext == ".cxx";
}

}  // namespace

bool MatchesCaptureFilter(const KernelId& kernel, const CaptureFilter& filter) {
    if (filter.role && kernel.role != *filter.role) {
        return false;
    }
    const llvm::StringRef requested{llvm::StringRef{filter.kernel}.rtrim('/')};
    return requested.empty() || requested == kernel.name || requested == kernel.name + "/" + kernel.variant;
}

llvm::Expected<std::vector<CompileCommand>> ReadCompileCommands(llvm::StringRef path) {
    llvm::SmallString<256> database_path{path};
    if (llvm::sys::fs::is_directory(path)) {
        llvm::sys::path::append(database_path, kCompileCommandsFilename);
    }

    std::string error_message;
    const std::unique_ptr<clang::tooling::JSONCompilationDatabase> database{
        clang::tooling::JSONCompilationDatabase::loadFromFile(
            database_path, error_message, clang::tooling::JSONCommandLineSyntax::AutoDetect)};
    if (!database) {
        return MakeError("cannot load compilation database '{0}': {1}", database_path.str(), error_message);
    }

    std::vector<CompileCommand> commands;
    std::vector<clang::tooling::CompileCommand> raw_commands{database->getAllCompileCommands()};
    commands.reserve(raw_commands.size());
    for (clang::tooling::CompileCommand& command : raw_commands) {
        commands.push_back(
            CompileCommand{std::move(command.Directory), std::move(command.Filename), std::move(command.CommandLine)});
    }
    return commands;
}

llvm::Expected<CaptureResult> LoadCapture(CaptureFormat format, llvm::StringRef path, const CaptureFilter& filter) {
    llvm::Expected<std::vector<CompileCommand>> commands{
        format == CaptureFormat::kJitLog ? ReadJitLogCommands(path) : ReadCompileCommands(path)};
    if (!commands) {
        return commands.takeError();
    }

    CaptureResult result;
    for (CompileCommand& command : *commands) {
        llvm::Expected<std::optional<Context>> context{IdentifyComputeContext(std::move(command))};
        if (!context) {
            result.errors.push_back(llvm::toString(context.takeError()));
            continue;
        }
        if (!*context) {
            ++result.skipped;
            continue;
        }
        if (MatchesCaptureFilter((*context)->kernel(), filter)) {
            result.contexts.push_back(std::move(**context));
        }
    }
    return result;
}

llvm::Expected<std::vector<Context>> ReadCaptureLog(llvm::StringRef path, const CaptureFilter& filter) {
    llvm::Expected<CaptureResult> result{LoadCapture(CaptureFormat::kJitLog, path, filter)};
    if (!result) {
        return result.takeError();
    }
    if (!result->errors.empty()) {
        return MakeError("{0}", result->errors.front());
    }
    return std::move(result->contexts);
}

std::optional<TriscWrapperInfo> InspectTriscWrapper(const Context& context) {
    const CompileCommand& command{context.command()};
    if (!HasTtMetalWrapperLayout(command)) {
        return std::nullopt;
    }
    const std::string_view wrapper_name{WrapperFilenameForRole(context.kernel().role)};
    if (wrapper_name.empty()) {
        return std::nullopt;
    }

    llvm::SmallString<256> wrapper_path{llvm::sys::path::parent_path(command.directory)};
    if (wrapper_path.empty()) {
        return std::nullopt;
    }
    llvm::sys::path::append(wrapper_path, wrapper_name);

    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer{llvm::MemoryBuffer::getFile(wrapper_path)};
    if (!buffer) {
        return std::nullopt;
    }

    TriscWrapperInfo info;
    info.wrapper_path = std::string{wrapper_path};

    llvm::StringRef rest{(*buffer)->getBuffer()};
    bool saw_kernel_main_decl{false};
    int conditional_depth{0};

    while (!rest.empty()) {
        auto [raw_line, next] = rest.split('\n');
        rest = next;
        const llvm::StringRef line{raw_line.trim()};
        if (line.empty() || line.starts_with("//")) {
            continue;
        }
        if (saw_kernel_main_decl) {
            if (const std::optional<llvm::StringRef> included{ParseQuotedInclude(line)}) {
                info.kernel_source = included->str();
            }
            break;
        }
        if (line == "void kernel_main();") {
            saw_kernel_main_decl = true;
            continue;
        }
        if (line.starts_with("#")) {
            const llvm::StringRef directive{line.drop_front().ltrim()};
            if (directive.starts_with("if")) {
                ++conditional_depth;
                continue;
            }
            if (directive.starts_with("endif")) {
                if (conditional_depth > 0) {
                    --conditional_depth;
                }
                continue;
            }
        }
        if (conditional_depth > 0) {
            continue;
        }
        if (const std::optional<llvm::StringRef> included{ParseQuotedInclude(line)}) {
            if (IsSourceExtension(*included)) {
                info.kernel_source = included->str();
            } else {
                info.prolog_includes.push_back(included->str());
            }
        }
    }

    return info;
}

bool MatchesSourceFilter(
    llvm::StringRef file,
    llvm::StringRef base_directory,
    std::span<const std::string> filters,
    llvm::StringRef working_directory) {
    if (filters.empty()) {
        return true;
    }
    if (file.empty()) {
        return false;
    }

    const std::string normalized_candidate{NormalizePath(file, base_directory)};
    for (const std::string& filter : filters) {
        if (filter.empty()) {
            continue;
        }
        const std::string normalized_filter{NormalizePath(filter, working_directory)};
        if (normalized_candidate == normalized_filter) {
            return true;
        }
        if (MatchesRelativeSuffix(normalized_candidate, filter)) {
            return true;
        }
    }
    return false;
}

}  // namespace tt::lint
