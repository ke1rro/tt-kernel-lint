#include "ttkl/contract/thread_input.hpp"

#include <optional>
#include <utility>

#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/InstrTypes.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"

namespace tt::lint::contract {
namespace {

using llvm::Instruction;
using llvm::Value;

std::optional<ThreadInput> InputOf(const llvm::GlobalVariable& variable) {
    if (!variable.isDeclaration()) {
        return std::nullopt;
    }
    const auto name{variable.getName()};
    if (name == "cb_interface") {
        return ThreadInput::kCircularBuffer;
    }
    if (name == "rta_l1_base" || name == "crta_l1_base") {
        return ThreadInput::kRuntimeArgument;
    }
    return std::nullopt;
}

class Trail {
    const llvm::DominatorTree& dominators_;
    ValueOrigin origin_;
    llvm::SmallPtrSet<const Value*, 32> seen_;
    llvm::SmallVector<const Value*, 32> open_;

    void Add(const Value* const value) {
        if (seen_.insert(value).second) {
            open_.push_back(value);
        }
    }

    void AddStoredValues(const llvm::AllocaInst& variable) {
        llvm::SmallVector<const Value*, 8> addresses{&variable};
        while (!addresses.empty()) {
            const auto* const address{addresses.pop_back_val()};
            for (const auto* const user : address->users()) {
                if (llvm::isa<llvm::GetElementPtrInst>(user)) {
                    addresses.push_back(user);
                } else if (const auto* const store{llvm::dyn_cast<llvm::StoreInst>(user)};
                           store != nullptr && store->getValueOperand() != address) {
                    Add(store->getValueOperand());
                } else if (!llvm::isa<llvm::LoadInst, llvm::LifetimeIntrinsic>(user)) {
                    origin_.is_partial = true;
                }
            }
        }
    }

    void AddSelectingBranches(const llvm::PHINode& choice) {
        const auto* const node{dominators_.getNode(choice.getParent())};
        if (node == nullptr || node->getIDom() == nullptr) {
            return;
        }
        const auto* const first{node->getIDom()->getBlock()};
        llvm::SmallPtrSet<const llvm::BasicBlock*, 16> visited;
        llvm::SmallVector<const llvm::BasicBlock*, 16> blocks{choice.block_begin(), choice.block_end()};
        while (!blocks.empty()) {
            const auto* const block{blocks.pop_back_val()};
            if (!visited.insert(block).second) {
                continue;
            }
            Add(block->getTerminator());
            if (block != first) {
                blocks.append(llvm::pred_begin(block), llvm::pred_end(block));
            }
        }
    }

    void VisitLoad(const llvm::LoadInst& load) {
        const auto* const object{llvm::getUnderlyingObject(load.getPointerOperand())};
        if (const auto* const variable{llvm::dyn_cast<llvm::AllocaInst>(object)}) {
            AddStoredValues(*variable);
            return;
        }
        if (const auto* const global{llvm::dyn_cast<llvm::GlobalVariable>(object)}) {
            if (const auto input{InputOf(*global)}) {
                origin_.inputs.insert(*input);
            } else {
                origin_.is_partial |= !global->isConstant();
            }
            return;
        }
        const auto* const base{llvm::dyn_cast<llvm::LoadInst>(object)};
        const auto* const source{
            base == nullptr
                ? nullptr
                : llvm::dyn_cast<llvm::GlobalVariable>(llvm::getUnderlyingObject(base->getPointerOperand()))};
        if (source == nullptr || InputOf(*source) != ThreadInput::kRuntimeArgument) {
            origin_.is_partial = true;
        }
    }

    void Visit(const Instruction& instruction) {
        if (instruction.isVolatile()) {
            origin_.inputs.insert(ThreadInput::kHardware);
            return;
        }
        if (const auto* const load{llvm::dyn_cast<llvm::LoadInst>(&instruction)}) {
            VisitLoad(*load);
        }
        if (const auto* const call{llvm::dyn_cast<llvm::CallBase>(&instruction)}) {
            if (call->isInlineAsm()) {
                origin_.inputs.insert(ThreadInput::kHardware);
            } else if (!call->doesNotAccessMemory()) {
                origin_.is_partial = true;
            }
        }
        for (const auto& operand : instruction.operands()) {
            Add(operand.get());
        }
        if (const auto* const choice{llvm::dyn_cast<llvm::PHINode>(&instruction)}) {
            AddSelectingBranches(*choice);
        }
    }

public:
    explicit Trail(const llvm::DominatorTree& dominators) : dominators_(dominators) {}

    ValueOrigin Follow(const Value& value) {
        Add(&value);
        while (!open_.empty()) {
            const auto* const next{open_.pop_back_val()};
            if (const auto* const instruction{llvm::dyn_cast<Instruction>(next)}) {
                Visit(*instruction);
            }
            origin_.is_partial |= llvm::isa<llvm::Argument>(next);
        }
        return std::move(origin_);
    }
};

}  // namespace

std::string_view ThreadInputName(const ThreadInput input) {
    switch (input) {
        case ThreadInput::kCircularBuffer: return "circular-buffers";
        case ThreadInput::kRuntimeArgument: return "runtime-arguments";
        case ThreadInput::kHardware: return "hardware";
    }
    return "unknown";
}

ValueOrigin OriginTracer::Trace(const Value& value) const { return Trail{dominators_}.Follow(value); }

}  // namespace tt::lint::contract
