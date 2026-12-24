#include "ttkl/contract/register_scope.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <utility>

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/PostDominators.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Dominators.h"

#include "call_frame.hpp"

namespace tt::lint::contract {

RegisterSet SharedRegistersOf(const HardwareEffect& access) {
    switch (access.space) {
        case StateSpace::kSfpuConfig:
            return access.address ? (RegisterSet{1} << *access.address) & kSharedSfpuRegisters : kSharedSfpuRegisters;
        case StateSpace::kReplay: {
            if (!access.address || !access.value || *access.address >= kReplaySlots) {
                return kSharedReplaySlots;
            }
            const std::uint32_t length{*access.value == 0 ? kReplaySlots : *access.value};
            const std::uint32_t last{std::min(*access.address + length, kReplaySlots)};
            return ((RegisterSet{1} << last) - (RegisterSet{1} << *access.address)) << kFirstReplayRegister;
        }
        case StateSpace::kUnresolved: return kAllSharedRegisters;
        default: return 0;
    }
}

namespace {

constexpr std::uint32_t kFirstTemplate{2};
constexpr std::uint32_t kLastTemplate{8};
constexpr std::uint32_t kFirstSequence{4};
constexpr std::uint32_t kSequences{4};
constexpr RegisterSet kUsedByAnySequence{0x10f};

struct RegisterAccess {
    const llvm::Instruction* site;
    RegisterSet certain;
    RegisterSet possible;
};

struct Alternatives {
    std::optional<RegisterSet> in_every;
    RegisterSet in_some{0};

    void Add(const RegisterSet certain, const RegisterSet possible) {
        in_every = in_every.value_or(kAllSharedRegisters) & certain;
        in_some |= possible;
    }
};

struct RegisterUse {
    RegisterSet reads{0};
    RegisterSet writes{0};
    RegisterSet certain_reads{0};

    void Merge(const RegisterUse& other) {
        reads |= other.reads;
        writes |= other.writes;
        certain_reads |= other.certain_reads;
    }
};

class ReplayContents {
    struct Slot {
        unsigned recordings{0};
        std::map<const llvm::Instruction*, RegisterUse> words;
    };
    std::array<Slot, kReplaySlots> slots_;

    template <class F>
    void ForEachSlot(const RegisterSet registers, const F& visit) {
        for (std::uint32_t slot{0}; slot < kReplaySlots; ++slot) {
            if (((registers >> (kFirstReplayRegister + slot)) & 1U) != 0) {
                visit(slots_.at(slot));
            }
        }
    }

public:
    void AddRecording(const RegisterSet registers) {
        ForEachSlot(registers, [](Slot& slot) { ++slot.recordings; });
    }

    void AddWord(const std::uint32_t slot, const llvm::Instruction& site, const RegisterUse& use) {
        slots_.at(slot).words[&site].Merge(use);
    }

    [[nodiscard]] RegisterSet AlwaysRead(const RegisterSet replayed) {
        RegisterSet result{0};
        ForEachSlot(replayed, [&](const Slot& slot) {
            auto common{slot.recordings == slot.words.size() ? kAllSharedRegisters : 0};
            for (const auto& word : slot.words) {
                common &= word.second.certain_reads;
            }
            result |= slot.recordings != 0 ? common : 0;
        });
        return result;
    }

    [[nodiscard]] RegisterUse PossiblyUsed(const RegisterSet replayed) {
        RegisterUse result;
        ForEachSlot(replayed, [&](const Slot& slot) {
            for (const auto& word : slot.words) {
                result.Merge(word.second);
            }
        });
        return result;
    }
};

class SequenceContents {
    std::array<Alternatives, kSequences> sequences_;

    template <class F>
    static void ForEachSequence(const RegisterSet registers, const F& visit) {
        for (std::uint32_t index{0}; index < kSequences; ++index) {
            if (((registers >> (kFirstSequence + index)) & 1U) != 0) {
                visit(index);
            }
        }
    }

    void Add(const RegisterSet written, const RegisterSet certain, const RegisterSet possible) {
        ForEachSequence(written, [&](const std::uint32_t index) { sequences_.at(index).Add(certain, possible); });
    }

public:
    void AddWrite(const HardwareEffect& write) {
        const bool is_unresolved{write.space == StateSpace::kUnresolved};
        if (!is_unresolved && (write.space != StateSpace::kSfpuConfig || write.access != AccessKind::kWrite)) {
            return;
        }
        if (write.value && !is_unresolved) {
            const RegisterSet used{RegistersUsedBySequence(*write.value)};
            Add(SharedRegistersOf(write), used, used);
        } else {
            AddUnknownWrite(SharedRegistersOf(write));
        }
    }

    void AddUnknownWrite(const RegisterSet written) { Add(written, 0, kUsedByAnySequence); }

    [[nodiscard]] RegisterSet AlwaysUsed(const RegisterSet read) const {
        RegisterSet result{0};
        ForEachSequence(read, [&](const std::uint32_t index) { result |= sequences_.at(index).in_every.value_or(0); });
        return result;
    }

    [[nodiscard]] RegisterSet PossiblyUsed(const RegisterSet read) const {
        RegisterSet result{0};
        ForEachSequence(read, [&](const std::uint32_t index) {
            const auto& [in_every, in_some]{sequences_.at(index)};
            result |= in_every ? in_some : kUsedByAnySequence;
        });
        return result;
    }
};

struct OwnerRecordings {
    ReplayContents replay;
    RegisterUse templates;
    SequenceContents sequences;
};

RegisterUse UseOf(const HardwareEffect& effect, const bool is_certain = false) {
    const auto registers{SharedRegistersOf(effect)};
    const bool is_unresolved{effect.space == StateSpace::kUnresolved};
    const bool is_read{effect.access == AccessKind::kRead};
    return {
        is_unresolved || is_read ? registers : 0,
        is_unresolved || !is_read ? registers : 0,
        is_certain && is_read ? registers : 0};
}

RegisterUse UseOf(const InstructionWord word, const Architecture architecture) {
    llvm::SmallVector<HardwareEffect, 4> effects;
    static_cast<void>(AppendInstructionEffects(word, architecture, effects));
    RegisterUse result;
    for (const auto& effect : effects) {
        result.Merge(UseOf(effect));
    }
    return result;
}

bool MayPassBetween(
    const llvm::Instruction& from, const llvm::Instruction& to, const std::vector<const llvm::Instruction*>& barriers) {
    const auto is_blocked{[&](const llvm::BasicBlock& block, const auto& concerns) {
        return llvm::any_of(barriers, [&](const llvm::Instruction* const barrier) {
            return barrier->getParent() == &block && concerns(*barrier);
        });
    }};
    const auto is_before_target{[&](const llvm::Instruction& barrier) { return barrier.comesBefore(&to); }};
    const auto is_after_source{[&](const llvm::Instruction& barrier) { return from.comesBefore(&barrier); }};
    if (from.getParent() == to.getParent() && from.comesBefore(&to)) {
        return !is_blocked(*from.getParent(), [&](const llvm::Instruction& barrier) {
            return is_after_source(barrier) && is_before_target(barrier);
        });
    }
    if (is_blocked(*from.getParent(), is_after_source)) {
        return false;
    }
    llvm::SmallPtrSet<const llvm::BasicBlock*, 16> seen;
    llvm::SmallVector<const llvm::BasicBlock*, 16> open{llvm::successors(from.getParent())};
    while (!open.empty()) {
        const auto* const block{open.pop_back_val()};
        if (!seen.insert(block).second) {
            continue;
        }
        if (block == to.getParent() && !is_blocked(*block, is_before_target)) {
            return true;
        }
        if (!is_blocked(*block, [](const llvm::Instruction&) { return true; })) {
            open.append(llvm::succ_begin(block), llvm::succ_end(block));
        }
    }
    return false;
}

struct Scope {
    std::uint32_t owner{0};
    std::vector<Hook*> entries;
    std::vector<Hook*> exits;
    std::vector<const StateAccess*> runs;
    std::vector<RegisterAccess> reads;
    std::vector<RegisterAccess> writes;

    [[nodiscard]] RegisterSet LoadedBefore(const llvm::Instruction& site, const llvm::DominatorTree& dominators) const {
        RegisterSet loaded{0};
        for (const auto& write : writes) {
            loaded |= dominators.dominates(write.site, &site) ? write.certain : 0;
        }
        return loaded;
    }

    [[nodiscard]] RegisterSet PossiblyLoadedBefore(
        const llvm::Instruction& site, const std::vector<const llvm::Instruction*>& starts) const {
        RegisterSet loaded{0};
        for (const auto& write : writes) {
            const bool adds{(write.possible & ~loaded) != 0};
            loaded |= adds && MayPassBetween(*write.site, site, starts) ? write.possible : 0;
        }
        return loaded;
    }

    [[nodiscard]] bool AlwaysPasses(
        const llvm::Instruction& entry,
        const llvm::Instruction& site,
        const llvm::PostDominatorTree& post_dominators) const {
        return post_dominators.dominates(&site, &entry) && llvm::none_of(exits, [&](const Hook* const exit) {
                   return MayPassBetween(entry, *exit->site, {&site});
               });
    }

    void Resolve(const llvm::DominatorTree& dominators, const llvm::PostDominatorTree& post_dominators) const {
        std::vector<const llvm::Instruction*> starts;
        starts.reserve(entries.size());
        for (const auto* const entry : entries) {
            starts.push_back(entry->site);
        }
        for (auto* const entry : entries) {
            RegisterSet possible{0};
            RegisterSet certain{0};
            for (const auto& read : reads) {
                possible |= read.possible & ~LoadedBefore(*read.site, dominators);
                if ((read.certain & ~certain) != 0 && AlwaysPasses(*entry->site, *read.site, post_dominators)) {
                    certain |= read.certain & ~PossiblyLoadedBefore(*read.site, starts);
                }
            }
            entry->registers = certain;
            entry->maybe_registers = possible & ~certain;
        }
        RegisterSet loaded{0};
        for (const auto& write : writes) {
            loaded |= write.possible;
        }
        for (auto* const exit : exits) {
            exit->registers = LoadedBefore(*exit->site, dominators);
            exit->maybe_registers = loaded & ~exit->registers;
        }
    }
};

std::optional<CallFrame> ScopeFrame(const llvm::Instruction& marker) {
    const auto is_scope{[](const llvm::DILocation& place) {
        const auto name{place.getScope()->getSubprogram()->getName()};
        return name.starts_with("OperationScope") || name.starts_with("~OperationScope");
    }};
    const llvm::DILocation* place{marker.getDebugLoc()};
    while (place != nullptr && !is_scope(*place)) {
        place = place->getInlinedAt();
    }
    while (place != nullptr && is_scope(*place)) {
        place = place->getInlinedAt();
    }
    return place != nullptr ? std::optional{FrameOf(*place)} : std::nullopt;
}

class ScopeTable {
    llvm::MapVector<CallFrame, Scope> scopes_;
    std::map<std::uint32_t, OwnerRecordings> recordings_;
    OwnerRecordings all_;
    Architecture architecture_;

    static bool IsScopeHook(const Hook& hook) {
        return hook.kind == HookKind::kOperationEnter || hook.kind == HookKind::kOperationLeave;
    }

    [[nodiscard]] Scope* OutermostAround(const llvm::Instruction& site) {
        Scope* outermost{nullptr};
        ForEachFrame(site, [&](const CallFrame& frame) {
            auto* const found{scopes_.find(frame)};
            outermost = found != scopes_.end() ? &found->second : outermost;
            return true;
        });
        return outermost;
    }

    void AddTemplate(OwnerRecordings& recordings, const StateAccess& access) {
        const auto word{access.effect.address.value_or(kFirstTemplate)};
        if (word < kFirstTemplate || word > kLastTemplate) {
            return;
        }
        const auto use{
            access.template_word ? UseOf(*access.template_word, architecture_)
                                 : RegisterUse{kAllSharedRegisters, kAllSharedRegisters, 0}};
        recordings.templates.Merge(use);
        recordings.sequences.AddUnknownWrite(use.writes);
    }

    void AddRecording(OwnerRecordings& recordings, const StateAccess& access) {
        const auto& effect{access.effect};
        recordings.sequences.AddWrite(effect);
        if (access.recorded_slot) {
            recordings.replay.AddWord(*access.recorded_slot, *access.site, UseOf(effect, access.is_certain));
        } else if (effect.space == StateSpace::kReplay && effect.access == AccessKind::kWrite) {
            recordings.replay.AddRecording(SharedRegistersOf(effect));
        } else if (effect.space == StateSpace::kMacroOperation && effect.access == AccessKind::kWrite) {
            AddTemplate(recordings, access);
        }
    }

    static bool IsMacroRun(const HardwareEffect& effect) {
        return effect.space == StateSpace::kMacroOperation && effect.access == AccessKind::kRead;
    }

    void Add(Scope& scope, const StateAccess& access) {
        if (access.recorded_slot) {
            return;
        }
        if (IsMacroRun(access.effect)) {
            scope.runs.push_back(&access);
            return;
        }
        const auto [reads, writes, certain_reads]{UseOf(access.effect, access.is_certain)};
        if (reads != 0) {
            scope.reads.push_back({access.site, certain_reads, reads});
        }
        if (writes != 0) {
            scope.writes.push_back({access.site, access.is_certain ? writes : 0, writes});
        }
    }

    static RegisterUse Expand(OwnerRecordings& recordings, const RegisterSet read) {
        auto result{recordings.replay.PossiblyUsed(read)};
        result.reads |= recordings.sequences.PossiblyUsed(read | result.reads);
        return result;
    }

    [[nodiscard]] RegisterSet ExpandCertain(OwnerRecordings& recordings, const RegisterSet read) const {
        const auto replayed{recordings.replay.AlwaysRead(read)};
        return replayed | all_.sequences.AlwaysUsed(read | replayed);
    }

    static RegisterUse ExpandTemplates(OwnerRecordings& recordings) {
        auto result{recordings.templates};
        result.Merge(Expand(recordings, result.reads));
        return result;
    }

    void ExpandRuns(Scope& scope) {
        auto& recordings{recordings_[scope.owner]};
        const auto add{[&](const llvm::Instruction* const site, const RegisterSet certain, const RegisterUse& use) {
            if (use.reads != 0) {
                scope.reads.push_back({site, certain, use.reads});
            }
            if (use.writes != 0) {
                scope.writes.push_back({site, 0, use.writes});
            }
        }};
        const auto reads{scope.reads};
        for (const auto& read : reads) {
            const auto expanded{Expand(recordings, read.possible)};
            add(read.site, ExpandCertain(recordings, read.certain) & ~expanded.writes, expanded);
        }
        for (const auto* const run : scope.runs) {
            add(run->site, 0, ExpandTemplates(recordings));
        }
    }

    [[nodiscard]] RegisterSet LoadedOutside(const StateAccess& access) {
        if (access.recorded_slot) {
            return 0;
        }
        const auto use{UseOf(access.effect)};
        return use.writes | (IsMacroRun(access.effect) ? ExpandTemplates(all_).writes : Expand(all_, use.reads).writes);
    }

public:
    ScopeTable(std::vector<Hook>& hooks, const Architecture architecture) : architecture_(architecture) {
        llvm::DenseMap<const Hook*, CallFrame> frames;
        for (auto& hook : hooks) {
            if (!IsScopeHook(hook)) {
                continue;
            }
            if (const auto frame{ScopeFrame(*hook.site)}) {
                scopes_[*frame].owner = hook.owner;
                frames[&hook] = *frame;
            } else {
                hook.maybe_registers = kAllSharedRegisters;
            }
        }
        llvm::DenseSet<const llvm::Instruction*> nested;
        for (auto& hook : hooks) {
            if (const auto frame{frames.find(&hook)}; frame != frames.end()) {
                auto& scope{scopes_[frame->second]};
                if (OutermostAround(*hook.site) != &scope) {
                    nested.insert(hook.site);
                }
            }
        }
        std::erase_if(hooks, [&](const Hook& hook) { return IsScopeHook(hook) && nested.contains(hook.site); });
        std::erase_if(hooks, [&](const Hook& hook) {
            return hook.kind == HookKind::kUnsupported && OutermostAround(*hook.site) != nullptr;
        });
        for (auto& hook : hooks) {
            if (IsScopeHook(hook)) {
                if (auto* const scope{OutermostAround(*hook.site)}) {
                    (hook.kind == HookKind::kOperationEnter ? scope->entries : scope->exits).push_back(&hook);
                }
            }
        }
    }

    ScopedAccesses Resolve(llvm::Function& function, const std::vector<Hook>& hooks, const ThreadAccesses& accesses) {
        ScopedAccesses result;
        for (const auto& access : accesses.accesses) {
            AddRecording(all_, access);
            if (auto* const scope{OutermostAround(*access.site)}) {
                AddRecording(recordings_[scope->owner], access);
                Add(*scope, access);
                result.owners[access.site] = scope->owner;
            } else if (UseOf(access.effect).reads != 0 && access.effect.space != StateSpace::kUnresolved) {
                result.unscoped_reads.push_back(&access);
            }
        }
        for (const auto& access : accesses.accesses) {
            const auto loaded{result.owners.contains(access.site) ? 0 : LoadedOutside(access)};
            if (loaded != 0) {
                result.unscoped_writes[access.site] |= loaded;
            }
        }
        for (const auto& hook : hooks) {
            auto* const scope{hook.kind == HookKind::kOpaque ? OutermostAround(*hook.site) : nullptr};
            if (scope != nullptr) {
                scope->reads.push_back({hook.site, 0, kAllSharedRegisters});
                scope->writes.push_back({hook.site, 0, kAllSharedRegisters});
            }
        }
        const llvm::DominatorTree dominators{function};
        const llvm::PostDominatorTree post_dominators{function};
        for (auto& [frame, scope] : scopes_) {
            ExpandRuns(scope);
            scope.Resolve(dominators, post_dominators);
        }
        return result;
    }
};

}  // namespace

ScopedAccesses ResolveOperationScopes(
    llvm::Function& function,
    std::vector<Hook>& hooks,
    const ThreadAccesses& accesses,
    const Architecture architecture) {
    return ScopeTable{hooks, architecture}.Resolve(function, hooks, accesses);
}

}  // namespace tt::lint::contract
