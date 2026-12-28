#include "ttkl/capture.hpp"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "clang/Tooling/JSONCompilationDatabase.h"
#include "llvm/Support/ErrorOr.h"
#include "llvm/Support/MemoryBuffer.h"

#include "ttkl/jit_capture.hpp"

namespace tt::lint {
namespace {

llvm::Expected<std::vector<Context>> SelectComputeContexts(
    std::vector<CompileCommand> commands, const CaptureFilter& filter) {
    std::vector<Context> contexts;
    for (CompileCommand& command : commands) {
        llvm::Expected<std::optional<Context>> context{IdentifyComputeContext(std::move(command))};
        if (!context) {
            return context.takeError();
        }
        if (*context && MatchesCaptureFilter((*context)->kernel(), filter)) {
            contexts.push_back(std::move(**context));
        }
    }
    return contexts;
}

}  // namespace

bool MatchesCaptureFilter(const KernelId& kernel, const CaptureFilter& filter) {
    if (filter.role && kernel.role != *filter.role) {
        return false;
    }
    const llvm::StringRef requested{llvm::StringRef{filter.kernel}.rtrim('/')};
    return requested.empty() || requested == kernel.name || requested == kernel.name + "/" + kernel.variant;
}

llvm::Expected<std::vector<Context>> ReadCaptureLog(const llvm::StringRef path, const CaptureFilter& filter) {
    const llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> log{llvm::MemoryBuffer::getFile(path)};
    if (!log) {
        return llvm::createStringError(log.getError(), "cannot open capture log '%s'", path.str().c_str());
    }
    llvm::Expected<std::vector<CompileCommand>> commands{ParseJitBuildLog((*log)->getBuffer())};
    if (!commands) {
        return commands.takeError();
    }
    return SelectComputeContexts(std::move(*commands), filter);
}

llvm::Expected<std::vector<Context>> ReadCompilationDatabase(const llvm::StringRef path, const CaptureFilter& filter) {
    std::string message;
    const std::unique_ptr<clang::tooling::JSONCompilationDatabase> database{
        clang::tooling::JSONCompilationDatabase::loadFromFile(
            path, message, clang::tooling::JSONCommandLineSyntax::AutoDetect)};
    if (!database) {
        return llvm::createStringError(llvm::inconvertibleErrorCode(), message);
    }
    std::vector<CompileCommand> commands;
    for (clang::tooling::CompileCommand& command : database->getAllCompileCommands()) {
        commands.push_back(
            CompileCommand{std::move(command.Directory), std::move(command.Filename), std::move(command.CommandLine)});
    }
    return SelectComputeContexts(std::move(commands), filter);
}

}  // namespace tt::lint
