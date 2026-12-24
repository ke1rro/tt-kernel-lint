#include "ttkl/contract/dest_reach.hpp"

#include <optional>
#include <set>
#include <tuple>
#include <utility>

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/IRBuilder.h"

#include "call_frame.hpp"

namespace tt::lint::contract {
namespace {

std::optional<CallFrame> CallerOf(const llvm::Instruction& marker) {
    const auto reporter{ReportingFrame(marker)};
    const llvm::DILocation* const call{reporter ? reporter->second : nullptr};
    return call != nullptr ? std::optional{FrameOf(*call)} : std::nullopt;
}

}  // namespace

void AddReachedTiles(llvm::Function& function, const ThreadAccesses& accesses, std::vector<Hook>& hooks) {
    llvm::DenseMap<CallFrame, llvm::SmallVector<Hook, 1>> bases;
    for (const auto& hook : hooks) {
        if (hook.kind == HookKind::kWindowBase) {
            if (const auto caller{CallerOf(*hook.site)}) {
                bases[*caller].push_back(hook);
            }
        }
    }
    llvm::erase_if(hooks, [](const Hook& hook) { return hook.kind == HookKind::kWindowBase; });
    const llvm::DominatorTree dominators{function};
    std::set<std::tuple<const llvm::BasicBlock*, const llvm::Instruction*, std::uint32_t>> known;
    for (const auto& [site, tiles] : accesses.far_dest_accesses) {
        const Hook* base{nullptr};
        ForEachFrame(*site, [&](const CallFrame& frame) {
            const auto found{bases.find(frame)};
            if (found != bases.end() && found->second.size() == 1) {
                base = &found->second.front();
            }
            return found == bases.end();
        });
        if (base == nullptr || !dominators.dominates(base->site, site) ||
            !known.emplace(site->getParent(), base->site, tiles).second) {
            continue;
        }
        llvm::IRBuilder<> builder{site};
        auto use{*base};
        use.kind = HookKind::kWindowUse;
        use.site = site;
        auto* const first{llvm::cast<llvm::CallBase>(base->site)->getArgOperand(1)};
        use.numbers.back() = builder.CreateAdd(first, builder.getInt32(tiles));
        hooks.push_back(std::move(use));
    }
}

}  // namespace tt::lint::contract
