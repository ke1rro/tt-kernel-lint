#include "footprint.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <utility>

#include "llvm/Analysis/PostDominators.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/Support/KnownBits.h"

#include "ttc/windows.hpp"

namespace ttc {
namespace {

using llvm::Value;
using Frame = std::pair<const llvm::DISubprogram*, const llvm::DILocation*>;

constexpr std::uint32_t kFirstShared{12};
constexpr std::uint32_t kConfigBase{0xffef0000U};
constexpr std::uint32_t kInstructionBuffer{0xffe40000U};
constexpr std::uint32_t kMacroOperationBase{0xffb80000U};
constexpr std::uint32_t kRegionMask{0xffff0000U};
constexpr std::size_t kMaximumTargets{8};
constexpr std::uint32_t kFirstConstant{11};
constexpr std::uint32_t kLastConstant{14};

struct Word {
    std::uint32_t known;
    std::uint32_t bits;

    [[nodiscard]] std::optional<std::uint32_t> Field(const unsigned shift, const std::uint32_t mask) const {
        if (((known >> shift) & mask) != mask) {
            return std::nullopt;
        }
        return (bits >> shift) & mask;
    }
};

Word Resolve(const Value& value, const llvm::DataLayout& layout) {
    const auto known{llvm::computeKnownBits(&value, layout)};
    return {
        static_cast<std::uint32_t>((known.Zero | known.One).getZExtValue()),
        static_cast<std::uint32_t>(known.One.getZExtValue())};
}

/** Addresses that a pointer may hold. An address with an unknown offset keeps its base and is marked inexact. */
class Targets {
    const llvm::DataLayout& layout_;
    std::set<const Value*> visited_;

public:
    std::set<std::uint32_t> addresses;
    bool is_exact{true};
    bool is_instruction_buffer{false};

    explicit Targets(const llvm::DataLayout& layout) : layout_(layout) {}

    void Add(const Value* const value, const std::uint32_t offset) {
        if (addresses.size() > kMaximumTargets || (llvm::isa<llvm::PHINode>(value) && !visited_.insert(value).second)) {
            is_exact = false;
            return;
        }
        if (const auto* const number{llvm::dyn_cast<llvm::ConstantInt>(value)}) {
            addresses.insert(static_cast<std::uint32_t>(number->getZExtValue()) + offset);
        } else if (value->getName() == "__instrn_buffer") {
            is_instruction_buffer = true;
        } else if (const auto* const pointer{llvm::dyn_cast<llvm::GEPOperator>(value)}) {
            llvm::APInt step{layout_.getIndexTypeSizeInBits(pointer->getType()), 0};
            const bool is_constant{pointer->accumulateConstantOffset(layout_, step)};
            is_exact &= is_constant;
            Add(pointer->getPointerOperand(),
                is_constant ? offset + static_cast<std::uint32_t>(step.getZExtValue()) : offset);
        } else if (const auto* const choice{llvm::dyn_cast<llvm::SelectInst>(value)}) {
            Add(choice->getTrueValue(), offset);
            Add(choice->getFalseValue(), offset);
        } else if (const auto* const merge{llvm::dyn_cast<llvm::PHINode>(value)}) {
            for (const auto& incoming : merge->incoming_values()) {
                Add(incoming.get(), offset);
            }
        } else if (const auto* const operation{llvm::dyn_cast<llvm::Operator>(value)};
                   operation != nullptr && (operation->getOpcode() == llvm::Instruction::IntToPtr ||
                                            operation->getOpcode() == llvm::Instruction::PtrToInt ||
                                            operation->getOpcode() == llvm::Instruction::BitCast)) {
            Add(operation->getOperand(0), offset);
        } else if (
            operation != nullptr &&
            (operation->getOpcode() == llvm::Instruction::Add || operation->getOpcode() == llvm::Instruction::Or)) {
            const auto* const step{llvm::dyn_cast<llvm::ConstantInt>(operation->getOperand(1))};
            is_exact &= step != nullptr;
            Add(operation->getOperand(0),
                step != nullptr ? offset + static_cast<std::uint32_t>(step->getZExtValue()) : offset);
        } else {
            is_exact = false;
        }
    }
};

class Collector {
    const llvm::DataLayout& layout_;
    std::uint32_t bank_words_;
    std::map<Frame, const Hook*> reporters_;
    std::vector<StateWrite> writes_;
    std::uint32_t next_recorded_{0};
    std::uint32_t left_to_record_{0};
    const llvm::Instruction* recording_{nullptr};

    [[nodiscard]] bool IsRecording() const { return left_to_record_ != 0; }

    void StartRecording(
        const llvm::Instruction& site,
        const std::optional<std::uint32_t> start,
        const std::optional<std::uint32_t> length,
        const std::optional<std::uint32_t> is_executing) {
        if (is_executing == 1U) {
            return;
        }
        if (!start || !length || !is_executing) {
            Add(site, StateSpace::kUnresolved, std::nullopt, ~0U, std::nullopt);
            return;
        }
        recording_ = &site;
        next_recorded_ = *start;
        left_to_record_ = *length == 0 ? kReplaySlots : *length;
    }

    void StopRecording() {
        if (IsRecording()) {
            left_to_record_ = 0;
            Add(*recording_, StateSpace::kUnresolved, std::nullopt, ~0U, std::nullopt);
        }
    }

    void AddReporter(const Hook& hook) {
        const llvm::DILocation* const marker{hook.site->getDebugLoc()};
        if (marker == nullptr || marker->getInlinedAt() == nullptr) {
            return;
        }
        const auto* const owner{marker->getInlinedAt()};
        reporters_.emplace(Frame{owner->getScope()->getSubprogram(), owner->getInlinedAt()}, &hook);
    }

    [[nodiscard]] const Hook* ReporterOf(const llvm::Instruction& site) const {
        for (const llvm::DILocation* frame{site.getDebugLoc()}; frame != nullptr; frame = frame->getInlinedAt()) {
            const auto found{reporters_.find({frame->getScope()->getSubprogram(), frame->getInlinedAt()})};
            if (found != reporters_.end()) {
                return found->second;
            }
        }
        return nullptr;
    }

    void Add(
        const llvm::Instruction& site,
        const StateSpace space,
        const std::optional<std::uint32_t> address,
        const std::uint32_t mask,
        const std::optional<std::uint32_t> value) {
        const bool is_deferred_load{
            IsRecording() &&
            (space == StateSpace::kReplay || space == StateSpace::kReplayRead || space == StateSpace::kSfpuConfig)};
        writes_.push_back(
            {&site,
             is_deferred_load ? StateSpace::kUnresolved : space,
             address,
             mask,
             value,
             IsRecording() ? std::optional{next_recorded_} : std::nullopt,
             ReporterOf(site)});
    }

    void AddWord(const llvm::Instruction& site, const Value& encoded) {
        const bool is_recorded{IsRecording()};
        AddInstruction(site, encoded);
        if (is_recorded && IsRecording()) {
            ++next_recorded_;
            --left_to_record_;
        }
    }

    void AddInstruction(const llvm::Instruction& site, const Value& encoded) {
        const Word word{Resolve(encoded, layout_)};
        const auto opcode{word.Field(24, 0xff)};
        if (!opcode) {
            Add(site, StateSpace::kUnresolved, std::nullopt, ~0U, std::nullopt);
            return;
        }
        switch (*opcode) {
            case 0xb2:
                Add(site, StateSpace::kThreadConfig, word.Field(16, 0xff), 0xffff, word.Field(0, 0xffff));
                return;
            case 0xb0: {
                const auto address{word.Field(0, 0x7fff)};
                const bool is_wide{word.Field(15, 1).value_or(1) != 0};
                for (std::uint32_t i{0}; i < (is_wide ? 4U : 1U); ++i) {
                    Add(site,
                        StateSpace::kConfig,
                        address ? std::optional{*address + i} : std::nullopt,
                        ~0U,
                        std::nullopt);
                }
                return;
            }
            case 0xb3:
            case 0xb4:
            case 0xb5:
            case 0xb6: {
                const unsigned shift{8 * (*opcode - 0xb3)};
                const auto data{word.Field(8, 0xff)};
                Add(site,
                    StateSpace::kConfig,
                    word.Field(0, 0xff),
                    word.Field(16, 0xff).value_or(0xff) << shift,
                    data ? std::optional{*data << shift} : std::nullopt);
                return;
            }
            case 0xb7:
            case 0xb8:
                Add(site, StateSpace::kConfig, word.Field(0, *opcode == 0xb7 ? 0x7ff : 0xff), ~0U, std::nullopt);
                return;
            case 0x48:
                if (word.Field(21, 1).value_or(0) == 0) {
                    Add(site, StateSpace::kThconFlop, word.Field(6, 0x7f), ~0U, std::nullopt);
                }
                return;
            case 0x91: Add(site, StateSpace::kSfpuConfig, word.Field(4, 0xf), ~0U, word.Field(8, 0xffff)); return;
            case 0x04:
                AddReplay(site, word.Field(0, 1), word.Field(14, 0x3ff), word.Field(4, 0x3ff), word.Field(1, 1));
                return;
            default: AddConstantReads(site, word, *opcode); return;
        }
    }

    void AddConstantReads(const llvm::Instruction& site, const Word& word, const std::uint32_t opcode) {
        constexpr std::uint32_t kStore{0x72};
        constexpr std::uint32_t kRound{0x8e};
        constexpr std::array<std::uint32_t, 4> kThreeOperands{0x84, 0x85, 0x86, 0x98};
        constexpr std::array<std::uint32_t, 23> kOneOperand{0x76, 0x77, 0x78, 0x79, 0x7a, 0x7b, 0x7c, 0x7d,
                                                            0x7e, 0x7f, 0x80, 0x81, 0x82, 0x83, 0x89, 0x8d,
                                                            0x8e, 0x90, 0x92, 0x94, 0x96, 0x97, 0x99};
        const bool has_three{llvm::is_contained(kThreeOperands, opcode)};
        if (opcode == kStore) {
            AddConstantRead(site, word.Field(20, 0xf));
        }
        if (has_three || llvm::is_contained(kOneOperand, opcode)) {
            AddConstantRead(site, word.Field(8, 0xf));
        }
        if (has_three || opcode == kRound) {
            AddConstantRead(site, word.Field(12, 0xf));
        }
        if (has_three) {
            AddConstantRead(site, word.Field(16, 0xf));
        }
    }

    void AddReplay(
        const llvm::Instruction& site,
        const std::optional<std::uint32_t> is_recording,
        const std::optional<std::uint32_t> start,
        const std::optional<std::uint32_t> length,
        const std::optional<std::uint32_t> is_executing) {
        if (is_recording.value_or(1) != 0) {
            Add(site, StateSpace::kReplay, start, ~0U, length);
            StartRecording(site, start, length, is_executing);
        }
        if (is_recording.value_or(0) == 0) {
            Add(site, StateSpace::kReplayRead, start, 0, length);
        }
    }

    void AddConstantRead(const llvm::Instruction& site, const std::optional<std::uint32_t> source) {
        if (source && *source >= kFirstConstant && *source <= kLastConstant) {
            Add(site, StateSpace::kSfpuConstantRead, source, 0, std::nullopt);
        }
    }

    void AddBuiltin(const llvm::CallBase& call, const llvm::StringRef name) {
        const auto argument{
            [&](const unsigned index) { return Resolve(*call.getArgOperand(index), layout_).Field(0, ~0U); }};
        if (name == "__builtin_rvtt_ttreplay") {
            constexpr unsigned kLength{1};
            constexpr unsigned kStart{4};
            constexpr unsigned kExecute{5};
            constexpr unsigned kRecord{6};
            AddReplay(call, argument(kRecord), argument(kStart), argument(kLength), argument(kExecute));
        } else if (name == "__builtin_rvtt_sfpreadlreg") {
            AddConstantRead(call, argument(call.arg_size() - 1));
        } else if (name.starts_with("__builtin_rvtt_") && name.contains("config")) {
            Add(call, StateSpace::kSfpuConfig, argument(call.arg_size() - 1), ~0U, std::nullopt);
        }
    }

    void AddStore(const llvm::Instruction& site, const Value& pointer, const Value& stored) {
        Targets targets{layout_};
        targets.Add(&pointer, 0);
        if (targets.is_instruction_buffer) {
            AddWord(site, stored);
            return;
        }
        std::set<std::pair<StateSpace, std::optional<std::uint32_t>>> places;
        for (const auto address : targets.addresses) {
            const auto region{address & kRegionMask};
            const std::uint32_t word{(address - region) / 4};
            const auto place{
                [&](const std::uint32_t index) { return targets.is_exact ? std::optional{index} : std::nullopt; }};
            if (region == kInstructionBuffer) {
                AddWord(site, stored);
            } else if (region == kConfigBase) {
                places.emplace(StateSpace::kConfig, place(word % bank_words_));
            } else if (region == kMacroOperationBase) {
                places.emplace(StateSpace::kMacroOperation, place(word));
            }
        }
        const Word word{Resolve(stored, layout_)};
        for (const auto& [space, address] : places) {
            Add(site, space, address, ~0U, word.Field(0, ~0U));
        }
    }

public:
    Collector(const llvm::DataLayout& layout, const std::vector<Hook>& hooks, const std::uint32_t bank_words) :
        layout_(layout), bank_words_(bank_words) {
        for (const auto& hook : hooks) {
            switch (hook.kind) {
                case HookKind::kConfigure:
                case HookKind::kReconfigure:
                case HookKind::kInit:
                case HookKind::kExecute:
                case HookKind::kUninit:
                case HookKind::kUnsupported: AddReporter(hook); break;
                default: break;
            }
        }
    }

    std::vector<StateWrite> Run(const llvm::Function& function) {
        for (const auto& block : function) {
            for (const auto& instruction : block) {
                if (const auto* const store{llvm::dyn_cast<llvm::StoreInst>(&instruction)}) {
                    if (store->isVolatile() && store->getValueOperand()->getType()->isIntegerTy(32)) {
                        AddStore(instruction, *store->getPointerOperand(), *store->getValueOperand());
                    }
                    continue;
                }
                const auto* const call{llvm::dyn_cast<llvm::CallBase>(&instruction)};
                if (call != nullptr && call->getCalledFunction() != nullptr) {
                    const auto name{call->getCalledFunction()->getName()};
                    if (name.starts_with("__builtin_rvtt_")) {
                        StopRecording();
                    }
                    AddBuiltin(*call, name);
                    continue;
                }
                const auto* const text{
                    call != nullptr ? llvm::dyn_cast<llvm::InlineAsm>(call->getCalledOperand()) : nullptr};
                if (text == nullptr) {
                    continue;
                }
                if (text->getAsmString().starts_with(".ttinsn")) {
                    AddWord(instruction, *call->getArgOperand(0));
                } else if (text->getAsmString().starts_with("sw ") && call->arg_size() == 2) {
                    AddStore(instruction, *call->getArgOperand(1), *call->getArgOperand(0));
                }
            }
            StopRecording();
        }
        return std::move(writes_);
    }
};

constexpr bool IsRead(const StateSpace space) {
    return space == StateSpace::kSfpuConstantRead || space == StateSpace::kReplayRead;
}

std::optional<RegisterSet> SharedRegisters(const StateWrite& access) {
    switch (access.space) {
        case StateSpace::kSfpuConfig:
        case StateSpace::kSfpuConstantRead:
            if (!access.address) {
                return std::nullopt;
            }
            return *access.address >= kFirstShared && *access.address < kFirstShared + kSharedConstants
                       ? RegisterSet{1} << (*access.address - kFirstShared)
                       : 0U;
        case StateSpace::kReplay:
        case StateSpace::kReplayRead: {
            if (!access.address || !access.value || *access.address >= kReplaySlots) {
                return std::nullopt;
            }
            const std::uint32_t length{*access.value == 0 ? kReplaySlots : *access.value};
            const std::uint32_t last{std::min(*access.address + length, kReplaySlots)};
            return ((RegisterSet{1} << last) - (RegisterSet{1} << *access.address)) << kSharedConstants;
        }
        case StateSpace::kUnresolved: return std::nullopt;
        default: return 0U;
    }
}

std::optional<Frame> ContractFrame(const llvm::Instruction& hook) {
    const auto is_contract{[](const llvm::DILocation& place) {
        const auto name{place.getScope()->getSubprogram()->getName()};
        return name.starts_with("Contract") || name.starts_with("~Contract");
    }};
    const llvm::DILocation* place{hook.getDebugLoc()};
    bool is_found{false};
    while (place != nullptr && (!is_found || is_contract(*place))) {
        is_found |= is_contract(*place);
        place = place->getInlinedAt();
    }
    return place != nullptr ? std::optional{Frame{place->getScope()->getSubprogram(), place->getInlinedAt()}}
                            : std::nullopt;
}

struct RegisterAccess {
    const llvm::Instruction* site;
    RegisterSet registers;
};

struct ContractUse {
    std::vector<Hook*> entries;
    std::vector<Hook*> exits;
    std::vector<RegisterAccess> reads;
    std::vector<RegisterAccess> writes;
    bool is_decoded{true};

    [[nodiscard]] const Hook& AnyHook() const { return *(entries.empty() ? exits : entries).front(); }
    [[nodiscard]] const Value* Owner() const { return AnyHook().numbers.front(); }
    [[nodiscard]] const llvm::Instruction* Site() const { return AnyHook().site; }

    void Add(const StateWrite& access, const std::optional<RegisterSet> registers) {
        is_decoded &= registers.has_value();
        (IsRead(access.space) ? reads : writes).push_back({access.site, registers.value_or(0)});
    }

    [[nodiscard]] RegisterSet LoadedBefore(const llvm::Instruction& site, const llvm::DominatorTree& dominators) const {
        RegisterSet loaded{0};
        for (const auto& write : writes) {
            loaded |= dominators.dominates(write.site, &site) ? write.registers : 0;
        }
        return loaded;
    }

    [[nodiscard]] ContractGap KeepDeclaration() const {
        for (const auto& hooks : {entries, exits}) {
            for (auto* const hook : hooks) {
                hook->maybe_registers = std::exchange(hook->registers, 0);
            }
        }
        ContractGap gap;
        gap.site = Site();
        gap.is_decoded = false;
        return gap;
    }

    std::optional<ContractGap> Refine(
        const llvm::DominatorTree& dominators, const llvm::PostDominatorTree& post_dominators) const {
        if (!is_decoded) {
            return KeepDeclaration();
        }
        RegisterSet loaded{0};
        for (const auto& write : writes) {
            loaded |= write.registers;
        }
        std::uint32_t declared_uses{entries.empty() ? ~0U : 0U};
        std::uint32_t declared_loads{exits.empty() ? ~0U : 0U};
        ContractGap gap;
        gap.site = Site();
        for (auto* const entry : entries) {
            RegisterSet used{0};
            RegisterSet certain{0};
            for (const auto& read : reads) {
                const auto registers{read.registers & ~LoadedBefore(*read.site, dominators)};
                used |= registers;
                certain |= post_dominators.dominates(read.site, entry->site) ? registers : 0;
            }
            declared_uses |= CellsOf(entry->registers);
            entry->registers = certain;
            entry->maybe_registers = used & ~certain;
            gap.undeclared_uses |= CellsOf(used & ~loaded);
            gap.unordered |= CellsOf(used & loaded);
        }
        for (auto* const exit : exits) {
            declared_loads |= CellsOf(exit->registers);
            exit->registers = LoadedBefore(*exit->site, dominators);
            exit->maybe_registers = loaded & ~exit->registers;
            gap.conditional |= CellsOf(exit->maybe_registers);
        }
        gap.undeclared_uses &= ~declared_uses;
        gap.undeclared_loads = CellsOf(loaded) & ~declared_loads;
        return (gap.undeclared_uses | gap.undeclared_loads | gap.unordered | gap.conditional) != 0 ? std::optional{gap}
                                                                                                   : std::nullopt;
    }
};

class ContractUses {
    std::map<Frame, ContractUse> contracts_;

public:
    template <class F>
    void ForEachAround(const llvm::Instruction& site, const F& f) {
        for (const llvm::DILocation* place{site.getDebugLoc()}; place != nullptr; place = place->getInlinedAt()) {
            const auto found{contracts_.find({place->getScope()->getSubprogram(), place->getInlinedAt()})};
            if (found != contracts_.end()) {
                f(found->second);
            }
        }
    }

    explicit ContractUses(std::vector<Hook>& hooks) {
        for (auto& hook : hooks) {
            if (hook.kind != HookKind::kRegistersUse && hook.kind != HookKind::kRegistersLoad) {
                continue;
            }
            if (const auto frame{ContractFrame(*hook.site)}) {
                auto& contract{contracts_[*frame]};
                (hook.kind == HookKind::kRegistersUse ? contract.entries : contract.exits).push_back(&hook);
            }
        }
        for (const auto& hook : hooks) {
            if (hook.kind == HookKind::kOpaque) {
                ForEachAround(*hook.site, [](ContractUse& contract) { contract.is_decoded = false; });
            }
        }
    }

    [[nodiscard]] std::vector<ContractGap> Refine(llvm::Function& function) const {
        const llvm::DominatorTree dominators{function};
        const llvm::PostDominatorTree post_dominators{function};
        std::vector<ContractGap> gaps;
        for (const auto& [frame, contract] : contracts_) {
            if (const auto gap{contract.Refine(dominators, post_dominators)}) {
                gaps.push_back(*gap);
            }
        }
        return gaps;
    }
};

struct RecordedRead {
    const Value* owner;
    std::uint32_t slot;
    RegisterSet registers;
};

}  // namespace

std::vector<ContractGap> RefineContracts(
    const llvm::Function& function, std::vector<Hook>& hooks, const std::uint32_t bank_words) {
    ContractUses contracts{hooks};
    const auto accesses{CollectAccesses(function, hooks, bank_words)};
    std::vector<RecordedRead> recorded;
    for (const auto& access : accesses) {
        const auto registers{SharedRegisters(access)};
        if (registers == RegisterSet{0}) {
            continue;
        }
        contracts.ForEachAround(*access.site, [&](ContractUse& contract) {
            if (access.recorded_slot && registers) {
                recorded.push_back({contract.Owner(), *access.recorded_slot, *registers});
            } else {
                contract.Add(access, registers);
            }
        });
    }
    for (const auto& access : accesses) {
        const auto replayed{access.space == StateSpace::kReplayRead ? SharedRegisters(access) : std::nullopt};
        if (!replayed) {
            continue;
        }
        contracts.ForEachAround(*access.site, [&](ContractUse& contract) {
            for (const auto& read : recorded) {
                if (read.owner == contract.Owner() && ((*replayed >> (kSharedConstants + read.slot)) & 1U) != 0) {
                    contract.reads.push_back({access.site, read.registers});
                }
            }
        });
    }
    return contracts.Refine(const_cast<llvm::Function&>(function));
}

std::vector<StateWrite> CollectAccesses(
    const llvm::Function& function, const std::vector<Hook>& hooks, const std::uint32_t bank_words) {
    return Collector{function.getParent()->getDataLayout(), hooks, bank_words}.Run(function);
}

}  // namespace ttc
