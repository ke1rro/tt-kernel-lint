#include <array>
#include <atomic>
#include <chrono>
#include <string>
#include <utility>
#include <vector>

#include "llvm/ADT/StringExtras.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/capture.hpp"

#include "ttkl/contract/state_access.hpp"
#include "ttkl/contract/kernel_lowering.hpp"
#include "ttkl/contract/solver.hpp"
#include "ttkl/contract/shared_state.hpp"

namespace {

using Clock = std::chrono::steady_clock;

llvm::cl::opt<std::string> jit_log{"jit-log", llvm::cl::desc("TT-Metal JIT log"), llvm::cl::Required};
llvm::cl::opt<std::string> role{"role", llvm::cl::desc("unpack, math or pack"), llvm::cl::Required};
llvm::cl::opt<std::string> kernel{"kernel", llvm::cl::desc("Only kernels whose name contains this text")};
llvm::cl::list<std::string> include_directories{"I", llvm::cl::desc("Directory searched first"), llvm::cl::Prefix};
llvm::cl::opt<std::string> overlay{"overlay", llvm::cl::desc("Header replacements written by attach.py")};
llvm::cl::opt<unsigned> partition_limit{"partition-limit", llvm::cl::init(64)};
llvm::cl::opt<bool> path_insensitive{"path-insensitive", llvm::cl::desc("Join all states at every block")};
llvm::cl::opt<bool> all_sites{"all-sites", llvm::cl::desc("Also report satisfied sites")};
llvm::cl::opt<bool> footprint{"footprint", llvm::cl::desc("List the writes to persistent state and stop")};
llvm::cl::opt<bool> distrust_unreported{
    "distrust-unreported", llvm::cl::desc("Treat writes that no hook reports as unknown effects")};
llvm::cl::opt<bool> print_ir{"print-ir", llvm::cl::desc("Print the inlined IR and stop")};

Clock::time_point FencedNow() {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const auto now{Clock::now()};
    std::atomic_thread_fence(std::memory_order_seq_cst);
    return now;
}

constexpr llvm::StringLiteral KindName(const tt::lint::contract::HookKind kind) {
    switch (kind) {
        case tt::lint::contract::HookKind::kConfigure: return "configure";
        case tt::lint::contract::HookKind::kReconfigure: return "reconfigure";
        case tt::lint::contract::HookKind::kInit: return "init";
        case tt::lint::contract::HookKind::kExecute: return "execute";
        case tt::lint::contract::HookKind::kUninit: return "uninit";
        case tt::lint::contract::HookKind::kUnsupported: return "unsupported";
        case tt::lint::contract::HookKind::kOpaque: return "opaque";
        case tt::lint::contract::HookKind::kThreadInit: return "thread-init";
        case tt::lint::contract::HookKind::kSilentPush: return "silent-push";
        case tt::lint::contract::HookKind::kSilentPop: return "silent-pop";
        case tt::lint::contract::HookKind::kWindowOpen: return "open";
        case tt::lint::contract::HookKind::kWindowUse: return "use";
        case tt::lint::contract::HookKind::kWindowClose: return "close";
        case tt::lint::contract::HookKind::kWindowCover: return "cover";
        case tt::lint::contract::HookKind::kRegistersUse: return "use-registers";
        case tt::lint::contract::HookKind::kRegistersLoad: return "load-registers";
        case tt::lint::contract::HookKind::kRegistersForget: return "forget-registers";
        case tt::lint::contract::HookKind::kContractPush: return "contract-push";
        case tt::lint::contract::HookKind::kContractPop: return "contract-pop";
        case tt::lint::contract::HookKind::kWindowDrop: return "drop";
        case tt::lint::contract::HookKind::kAssertion: return "assert";
        case tt::lint::contract::HookKind::kExit: return "exit";
    }
    return "unknown";
}

constexpr llvm::StringLiteral ClauseName(const tt::lint::contract::Clause clause) {
    switch (clause) {
        case tt::lint::contract::Clause::kSeat: return "seat";
        case tt::lint::contract::Clause::kLive: return "live";
        case tt::lint::contract::Clause::kField: return "field";
        case tt::lint::contract::Clause::kSnapshot: return "snapshot";
        case tt::lint::contract::Clause::kTeardown: return "teardown";
        case tt::lint::contract::Clause::kWindow: return "window";
        case tt::lint::contract::Clause::kBalance: return "balance";
        case tt::lint::contract::Clause::kAssertion: return "assertion";
        case tt::lint::contract::Clause::kOwner: return "owner";
    }
    return "none";
}

std::string ShortName(const llvm::StringRef name) { return name.substr(name.rfind(':') + 1).str(); }

constexpr std::array<llvm::StringLiteral, tt::lint::contract::kSharedRegisters> kSharedRegisterNames{
    "LReg[12]", "LReg[13]", "LReg[14]", "Replay[0-7]", "Replay[8-15]", "Replay[16-23]", "Replay[24-31]"};

llvm::json::Array RegisterNames(const std::uint32_t registers) {
    llvm::json::Array names;
    for (std::size_t index{0}; index < kSharedRegisterNames.size(); ++index) {
        if (((registers >> index) & 1U) != 0) {
            names.push_back(kSharedRegisterNames.at(index));
        }
    }
    return names;
}

std::string SlotName(const tt::lint::contract::Slot slot, const tt::lint::contract::Names& names) {
    constexpr std::array<llvm::StringLiteral, 3> kWindows{"DestSection", "ReadableTiles", "WritableTiles"};
    if (slot.bank == tt::lint::contract::Bank::kWindow) {
        const auto window{static_cast<std::size_t>(slot.field / tt::lint::contract::kWindowInstances)};
        return (kWindows.at(window) + "[" + llvm::Twine(slot.field % tt::lint::contract::kWindowInstances) + "]").str();
    }
    if (slot.bank == tt::lint::contract::Bank::kRegister) {
        return kSharedRegisterNames.at(tt::lint::contract::CellOf(slot.field)).str();
    }
    if (slot.bank == tt::lint::contract::Bank::kControl) {
        constexpr std::array<llvm::StringLiteral, 3> kControls{"seat", "status", "teardown"};
        if (slot.unit != tt::lint::contract::kWindowUnit) {
            return kControls.at(slot.field).str();
        }
        return slot.field < tt::lint::contract::kSomeInstance
                   ? "condition"
                   : (kWindows.at(slot.field - tt::lint::contract::kSomeInstance) + "[?]").str();
    }
    return ShortName(names.Get(slot.field));
}

std::string ValueName(
    const tt::lint::contract::AbstractValue value, const bool is_operation, const tt::lint::contract::Names& names) {
    using Kind = tt::lint::contract::AbstractValue::Kind;
    switch (value.kind) {
        case Kind::kUnset: return "unset";
        case Kind::kUnknown: return "unknown";
        case Kind::kSymbol: return "symbolic";
        case Kind::kAtLeast: return ">=" + std::to_string(value.bits);
        case Kind::kConstant:
            return is_operation ? ShortName(names.Get(static_cast<std::uint16_t>(value.bits)))
                                : std::to_string(value.bits);
    }
    return "unknown";
}

llvm::json::Array Stack(const llvm::Instruction& site) {
    llvm::json::Array frames;
    for (const llvm::DILocation* frame{site.getDebugLoc()}; frame != nullptr; frame = frame->getInlinedAt()) {
        const auto file{frame->getFilename()};
        const auto name{llvm::demangle(frame->getScope()->getSubprogram()->getLinkageName())};
        const auto label{name.empty() ? frame->getScope()->getSubprogram()->getName() : llvm::StringRef{name}};
        frames.push_back(
            (label.split('(').first.rsplit(' ').second.empty() ? label.split('(').first
                                                               : label.split('(').first.rsplit(' ').second)
                .str() +
            "@" + file.substr(file.rfind('/') + 1).str() + ":" + std::to_string(frame->getLine()));
    }
    return frames;
}

llvm::json::Object Describe(const tt::lint::contract::SiteReport& site, const tt::lint::contract::Names& names) {
    const auto verdict{[&]() -> llvm::StringRef {
        if (site.violated != 0) {
            return site.satisfied + site.undecided == 0 ? "violated-on-all-states" : "violated-on-some-states";
        }
        if (site.undecided != 0) {
            return site.witness.in_last_iteration ? "violated-in-last-iteration" : "undecided";
        }
        return site.satisfied == 0 ? "silenced" : "satisfied";
    }()};
    llvm::json::Object result{
        {"kind", KindName(site.hook->kind)},
        {"verdict", verdict},
        {"states",
         llvm::json::Object{
             {"satisfied", site.satisfied},
             {"violated", site.violated},
             {"undecided", site.undecided},
             {"silenced", site.silenced}}},
        {"stack", Stack(*site.hook->site)}};
    if (!site.hook->records.empty()) {
        result["operation"] = ShortName(names.Get(site.hook->operation));
    }
    if (site.violated + site.undecided != 0) {
        const auto& witness{site.witness};
        const bool is_operation{
            witness.slot.bank == tt::lint::contract::Bank::kControl && witness.slot.field != 1 &&
            witness.slot.unit != tt::lint::contract::kWindowUnit};
        result["clause"] = ClauseName(witness.clause);
        result["slot"] = SlotName(witness.slot, names);
        result["expected"] = ValueName(witness.expected, is_operation, names);
        result["actual"] = ValueName(witness.actual, is_operation, names);
        result["path"] = llvm::json::Array(site.path);
        const auto describe{[&](const auto& requirements) {
            std::vector<std::string> described;
            for (const auto& [clause, slot] : requirements) {
                auto text{(ClauseName(clause) + ":" + SlotName(slot, names)).str()};
                if (!llvm::is_contained(described, text)) {
                    described.push_back(std::move(text));
                }
            }
            return llvm::json::Array(described);
        }};
        result["failed"] = describe(site.failed);
        result["unknown"] = describe(site.unknown);
        if (site.hook->kind == tt::lint::contract::HookKind::kAssertion) {
            result["origin"] = site.reads_device ? "device" : "thread";
        }
    }
    return result;
}

constexpr llvm::StringLiteral SpaceName(const tt::lint::contract::StateSpace space) {
    switch (space) {
        case tt::lint::contract::StateSpace::kConfig: return "config";
        case tt::lint::contract::StateSpace::kThreadConfig: return "thread-config";
        case tt::lint::contract::StateSpace::kThconFlop: return "thcon";
        case tt::lint::contract::StateSpace::kMacroOperation: return "mop";
        case tt::lint::contract::StateSpace::kReplay: return "replay";
        case tt::lint::contract::StateSpace::kSfpuConfig: return "sfpu-config";
        case tt::lint::contract::StateSpace::kSfpuConstantRead: return "sfpu-constant-read";
        case tt::lint::contract::StateSpace::kReplayRead: return "replay-read";
        case tt::lint::contract::StateSpace::kUnresolved: return "unresolved";
    }
    return "unknown";
}

llvm::json::Object Describe(const tt::lint::contract::StateWrite& write, const tt::lint::contract::Names& names) {
    llvm::json::Object result{{"space", SpaceName(write.space)}, {"mask", write.mask}, {"stack", Stack(*write.site)}};
    if (write.address) {
        result["address"] = *write.address;
    }
    if (write.value) {
        result["value"] = *write.value;
    }
    if (write.recorded_slot) {
        result["recorded_slot"] = *write.recorded_slot;
    }
    if (write.reported_by != nullptr) {
        result["hook"] = KindName(write.reported_by->kind);
        if (!write.reported_by->records.empty()) {
            result["operation"] = ShortName(names.Get(write.reported_by->operation));
        }
    }
    return result;
}

std::uint32_t BankWords(const tt::lint::CompileCommand& command) {
    constexpr std::uint32_t kWormholeBank{47 * 4};
    constexpr std::uint32_t kBlackholeBank{56 * 4};
    return llvm::is_contained(command.arguments, "-mcpu=tt-bh-tensix") ? kBlackholeBank : kWormholeBank;
}

using Replacements = std::vector<std::pair<std::string, std::string>>;

llvm::Expected<Replacements> ReadReplacements() {
    Replacements result;
    if (overlay.empty()) {
        return result;
    }
    const auto contents{llvm::MemoryBuffer::getFile(overlay)};
    if (!contents) {
        return llvm::createStringError(contents.getError(), "cannot read '%s'", overlay.c_str());
    }
    llvm::SmallVector<llvm::StringRef> lines;
    (*contents)->getBuffer().split(lines, '\n', -1, false);
    for (const auto line : lines) {
        const auto [original, replacement]{line.split('\t')};
        result.emplace_back(original.str(), replacement.str());
    }
    return result;
}

llvm::Error Analyze(const tt::lint::Context& context, const Replacements& replacements) {
    auto lowered{tt::lint::contract::LowerThread(context, include_directories, replacements)};
    if (!lowered) {
        return lowered.takeError();
    }
    if (print_ir) {
        lowered->module->print(llvm::outs(), nullptr);
        return llvm::Error::success();
    }
    auto* const entry{lowered->module->getFunction("_start")};
    if (entry == nullptr) {
        return llvm::createStringError("the module has no _start");
    }
    tt::lint::contract::Names names;
    const auto start{FencedNow()};
    const std::uint32_t bank_words{BankWords(context.command())};
    const auto result{tt::lint::contract::Solve(
        *entry, names, {partition_limit, !path_insensitive, distrust_unreported, bank_words})};
    const double solve_seconds{std::chrono::duration<double>(FencedNow() - start).count()};
    if (llvm::none_of(result.hooks, [](const tt::lint::contract::Hook& hook) {
            return hook.kind == tt::lint::contract::HookKind::kThreadInit;
        })) {
        return llvm::createStringError(
            "no contract is attached to the thread; check the -I directories and the overlay");
    }

    if (footprint) {
        llvm::json::Array writes;
        for (const auto& write : tt::lint::contract::CollectAccesses(*entry, result.hooks, bank_words)) {
            writes.push_back(Describe(write, names));
        }
        llvm::outs() << llvm::json::Value(
                            llvm::json::Object{
                                {"kernel", context.kernel().name},
                                {"role", role.getValue()},
                                {"writes", std::move(writes)}})
                     << '\n';
        return llvm::Error::success();
    }

    llvm::json::Array sites;
    std::size_t satisfied{0};
    for (const auto& site : result.sites) {
        const bool reported{site.violated + site.undecided != 0};
        satisfied += reported ? 0 : 1;
        if (reported || all_sites) {
            sites.push_back(Describe(site, names));
        }
    }
    llvm::json::Array gaps;
    for (const auto& gap : result.contract_gaps) {
        gaps.push_back(
            llvm::json::Object{
                {"uses", RegisterNames(gap.undeclared_uses)},
                {"loads", RegisterNames(gap.undeclared_loads)},
                {"unordered", RegisterNames(gap.unordered)},
                {"conditional", RegisterNames(gap.conditional)},
                {"decoded", gap.is_decoded},
                {"stack", Stack(*gap.site)}});
    }
    llvm::outs() << llvm::json::Value(
                        llvm::json::Object{
                            {"kernel", context.kernel().name},
                            {"variant", context.kernel().variant},
                            {"role", role.getValue()},
                            {"hooks", result.hooks.size()},
                            {"satisfied_sites", satisfied},
                            {"sites", std::move(sites)},
                            {"contract_gaps", std::move(gaps)},
                            {"opaque_calls", llvm::json::Array(result.opaque_calls)},
                            {"blocks", result.blocks},
                            {"transfers", result.transfers},
                            {"max_partitions", result.max_partitions},
                            {"joined_blocks", result.joined_blocks},
                            {"seconds",
                             llvm::json::Object{
                                 {"parse", lowered->parse_seconds},
                                 {"optimize", lowered->optimize_seconds},
                                 {"solve", solve_seconds}}}})
                 << '\n';
    return llvm::Error::success();
}

}  // namespace

int main(const int argc, const char* const* const argv) {
    llvm::cl::ParseCommandLineOptions(argc, argv, "Static backend of the unified contract prototype\n");
    tt::lint::CaptureFilter filter;
    filter.role = tt::lint::ParseThreadRole(role);
    filter.kernel = kernel.getValue();
    auto contexts{tt::lint::ReadCaptureLog(jit_log, filter)};
    if (!contexts) {
        llvm::errs() << "error: " << toString(contexts.takeError()) << '\n';
        return 2;
    }
    auto replacements{ReadReplacements()};
    if (!replacements) {
        llvm::errs() << "error: " << toString(replacements.takeError()) << '\n';
        return 2;
    }
    int failures{0};
    for (const auto& context : *contexts) {
        if (auto error{Analyze(context, *replacements)}) {
            llvm::errs() << "error: " << context.kernel().name << ": " << toString(std::move(error)) << '\n';
            ++failures;
        }
    }
    return failures == 0 ? 0 : 1;
}
