#include "ttkl/contract/checker.hpp"

#include <utility>

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/VirtualFileSystem.h"

#include "../error_util.hpp"
#include "report_builder.hpp"
#include "stopwatch.hpp"
#include "ttkl/contract/solver.hpp"

namespace tt::lint::contract {
namespace {

constexpr const char* kNoThreadMessage{
    "no contract is active in the thread; the kernel does not call the thread_init hook of TT-Metal"};

std::string SearchPathKey(const CompileCommand& command) {
    std::string key{command.directory};
    bool is_directory{false};
    for (const llvm::StringRef argument : command.arguments) {
        if (is_directory || argument.starts_with("-I") || argument.starts_with("-mcpu=")) {
            key += '\n';
            key += argument;
        }
        is_directory = argument == "-I";
    }
    return key;
}

}  // namespace

ContractChecker::ContractChecker(ContractLibrary library, const CheckOptions options) :
    library_(std::move(library)), options_(options) {}

llvm::Expected<const HookAttachment*> ContractChecker::AttachmentFor(const CompileCommand& command) {
    auto key{SearchPathKey(command)};
    if (const auto known{attachments_.find(key)}; known != attachments_.end()) {
        return &known->second;
    }
    auto attachment{HookAttachment::Attach(command, library_, *llvm::vfs::getRealFileSystem())};
    if (!attachment) {
        return attachment.takeError();
    }
    return &attachments_.emplace(std::move(key), std::move(*attachment)).first->second;
}

llvm::Expected<LoweredThread> ContractChecker::Lower(const Context& context) {
    auto attachment{AttachmentFor(context.command())};
    if (!attachment) {
        return attachment.takeError();
    }
    return LowerThread(context, (*attachment)->overlays());
}

llvm::Expected<ThreadReport> ContractChecker::Check(const Context& context) {
    auto architecture{ArchitectureOf(context.command())};
    if (!architecture) {
        return architecture.takeError();
    }
    ThreadReport report;
    report.kernel = context.kernel();
    report.architecture = *architecture;

    const Stopwatch attaching;
    auto attachment{AttachmentFor(context.command())};
    if (!attachment) {
        return attachment.takeError();
    }
    report.cost.attach_seconds = attaching.Seconds();

    auto lowered{LowerThread(context, (*attachment)->overlays())};
    if (!lowered) {
        return lowered.takeError();
    }
    report.cost.parse_seconds = lowered->parse_seconds;
    report.cost.optimize_seconds = lowered->optimize_seconds;

    Names names;
    const Stopwatch solving;
    const auto result{Solve(
        lowered->Entry(),
        (*attachment)->registers(),
        names,
        {options_.partition_limit, options_.path_sensitive, *architecture})};
    report.cost.solve_seconds = solving.Seconds();
    if (llvm::none_of(result.hooks, [](const Hook& hook) { return hook.kind == HookKind::kThreadInit; })) {
        return MakeError(kNoThreadMessage);
    }
    DescribeResult(
        lowered->Entry(), result, names, (*attachment)->operations(), library_.uncertain_consequences, report);
    return report;
}

}  // namespace tt::lint::contract
