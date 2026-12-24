#include "ttkl/contract/register_scope.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <utility>

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/PostDominators.h"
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

struct RegisterAccess {
    const llvm::Instruction* site;
    RegisterSet certain;
    RegisterSet possible;
};

struct Recording {
    std::uint32_t slot;
    RegisterSet registers;
};

struct Templates {
    std::optional<RegisterSet> in_every_scope;
    RegisterSet in_some_scope{0};
};

struct OwnerRecordings {
    std::vector<Recording> replay;
    Templates templates;

    [[nodiscard]] RegisterSet Expand(RegisterSet registers) const {
        for (const auto& [slot, read] : replay) {
            registers |= ((registers >> (kFirstReplayRegister + slot)) & 1U) != 0 ? read : 0;
        }
        return registers;
    }
};

RegisterSet ReadBy(const InstructionWord word, const Architecture architecture) {
    llvm::SmallVector<HardwareEffect, 4> effects;
    if (!AppendInstructionEffects(word, architecture, effects)) {
        return kAllSharedRegisters;
    }
    RegisterSet result{0};
    for (const auto& effect : effects) {
        result |= effect.access == AccessKind::kRead ? SharedRegistersOf(effect) : 0;
    }
    return result;
}

struct Scope {
    std::uint32_t owner{0};
    std::vector<Hook*> entries;
    std::vector<Hook*> exits;
    std::vector<const StateAccess*> runs;
    std::vector<RegisterAccess> reads;
    std::vector<RegisterAccess> writes;
    std::optional<RegisterSet> templates;

    [[nodiscard]] RegisterSet LoadedBefore(const llvm::Instruction& site, const llvm::DominatorTree& dominators) const {
        RegisterSet loaded{0};
        for (const auto& write : writes) {
            loaded |= dominators.dominates(write.site, &site) ? write.certain : 0;
        }
        return loaded;
    }

    void Resolve(const llvm::DominatorTree& dominators, const llvm::PostDominatorTree& post_dominators) const {
        for (auto* const entry : entries) {
            RegisterSet possible{0};
            RegisterSet certain{0};
            for (const auto& read : reads) {
                const auto open{~LoadedBefore(*read.site, dominators)};
                possible |= read.possible & open;
                certain |= post_dominators.dominates(read.site, entry->site) ? read.certain & open : 0;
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

    void AddTemplate(Scope& scope, const StateAccess& access) {
        if (access.effect.address && *access.effect.address < kFirstTemplate) {
            return;
        }
        const auto registers{access.template_word ? ReadBy(*access.template_word, architecture_) : kAllSharedRegisters};
        scope.templates = scope.templates.value_or(0) | registers;
    }

    void Add(Scope& scope, const StateAccess& access) {
        const auto& effect{access.effect};
        if (effect.space == StateSpace::kMacroOperation) {
            if (effect.access == AccessKind::kWrite) {
                AddTemplate(scope, access);
            } else {
                scope.runs.push_back(&access);
            }
            return;
        }
        const auto registers{SharedRegistersOf(effect)};
        if (registers == 0) {
            return;
        }
        const RegisterAccess entry{access.site, access.is_certain ? registers : 0, registers};
        if (access.recorded_slot && effect.space != StateSpace::kUnresolved) {
            recordings_[scope.owner].replay.push_back({*access.recorded_slot, registers});
        } else if (effect.space == StateSpace::kUnresolved) {
            scope.reads.push_back(entry);
            scope.writes.push_back(entry);
        } else {
            (effect.access == AccessKind::kRead ? scope.reads : scope.writes).push_back(entry);
        }
    }

    void MergeTemplates() {
        for (const auto& [frame, scope] : scopes_) {
            if (scope.templates) {
                auto& merged{recordings_[scope.owner].templates};
                merged.in_some_scope |= *scope.templates;
                merged.in_every_scope = merged.in_every_scope.value_or(kAllSharedRegisters) & *scope.templates;
            }
        }
    }

    void ExpandRuns(Scope& scope) {
        const auto& recordings{recordings_[scope.owner]};
        for (auto& read : scope.reads) {
            read.certain = recordings.Expand(read.certain);
            read.possible = recordings.Expand(read.possible);
        }
        for (const auto* const run : scope.runs) {
            const auto& templates{recordings.templates};
            const auto possible{recordings.Expand(templates.in_some_scope)};
            if (possible != 0) {
                scope.reads.push_back({run->site, recordings.Expand(templates.in_every_scope.value_or(0)), possible});
            }
        }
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
            if (auto* const scope{OutermostAround(*access.site)}) {
                Add(*scope, access);
                result.owners[access.site] = scope->owner;
            } else if (SharedRegistersOf(access.effect) != 0) {
                (access.effect.access == AccessKind::kRead ? result.unscoped_reads : result.unscoped_writes)
                    .push_back(&access);
            }
        }
        for (const auto& hook : hooks) {
            auto* const scope{hook.kind == HookKind::kOpaque ? OutermostAround(*hook.site) : nullptr};
            if (scope != nullptr) {
                scope->reads.push_back({hook.site, 0, kAllSharedRegisters});
                scope->writes.push_back({hook.site, 0, kAllSharedRegisters});
            }
        }
        MergeTemplates();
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
