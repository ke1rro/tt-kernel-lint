#include "soundness_reducer.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

#include "llvm/ADT/STLExtras.h"
#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/Local.h"

namespace tt::lint::soundness {
namespace {

using llvm::BasicBlock;
using llvm::Function;
using llvm::Instruction;

/** Applies variant `variant` of a simplification at place `place`. Returns false if that does not exist. */
using Simplification = bool (*)(Function& function, std::size_t place, std::size_t variant);

template <class T, class Accept>
T* Nth(Function& function, std::size_t place, const Accept& accept) {
    for (auto& block : function) {
        for (auto& instruction : block) {
            auto* const candidate{llvm::dyn_cast<T>(&instruction)};
            if (candidate != nullptr && accept(*candidate) && place-- == 0) {
                return candidate;
            }
        }
    }
    return nullptr;
}

void Clean(Function& function) {
    llvm::removeUnreachableBlocks(function);
    for (auto& block : llvm::make_early_inc_range(function)) {
        llvm::MergeBlockIntoPredecessor(&block);
    }
}

bool FixTerminator(Function& function, const std::size_t place, const std::size_t variant) {
    auto* const terminator{Nth<Instruction>(function, place, [](const Instruction& candidate) {
        return candidate.isTerminator() && candidate.getNumSuccessors() > 1;
    })};
    if (terminator == nullptr || variant >= terminator->getNumSuccessors()) {
        return false;
    }
    auto* const block{terminator->getParent()};
    auto* const kept{terminator->getSuccessor(static_cast<unsigned>(variant))};
    bool is_kept{false};
    for (auto* const successor : llvm::successors(block)) {
        if (successor == kept && !is_kept) {
            is_kept = true;
        } else {
            successor->removePredecessor(block, true);
        }
    }
    llvm::BranchInst::Create(kept, terminator->getIterator());
    terminator->eraseFromParent();
    Clean(function);
    return true;
}

bool RemoveCase(Function& function, const std::size_t place, const std::size_t variant) {
    auto* const choice{Nth<llvm::SwitchInst>(function, place, [](const auto&) { return true; })};
    if (choice == nullptr || variant >= choice->getNumCases()) {
        return false;
    }
    const auto option{std::next(choice->case_begin(), static_cast<std::ptrdiff_t>(variant))};
    option->getCaseSuccessor()->removePredecessor(choice->getParent(), true);
    choice->removeCase(option);
    Clean(function);
    return true;
}

bool RemoveInstruction(Function& function, const std::size_t place, const std::size_t variant) {
    auto* const instruction{Nth<Instruction>(
        function, place, [](const Instruction& candidate) { return !candidate.isTerminator(); })};
    if (instruction == nullptr) {
        return false;
    }
    if (instruction->getType()->isVoidTy() || instruction->use_empty()) {
        if (variant != 0) {
            return false;
        }
        instruction->eraseFromParent();
        return true;
    }
    llvm::SmallVector<llvm::Value*, 8> replacements;
    if (instruction->getType()->isIntegerTy()) {
        replacements.push_back(llvm::ConstantInt::get(instruction->getType(), 0));
        replacements.push_back(llvm::ConstantInt::get(instruction->getType(), 1));
    }
    for (auto& operand : instruction->operands()) {
        if (operand->getType() == instruction->getType() && operand != instruction) {
            replacements.push_back(operand);
        }
    }
    if (variant >= replacements.size()) {
        return false;
    }
    instruction->replaceAllUsesWith(replacements[variant]);
    instruction->eraseFromParent();
    return true;
}

bool ShrinkConstant(Function& function, std::size_t place, const std::size_t variant) {
    for (auto& block : function) {
        for (auto& instruction : block) {
            for (auto& operand : instruction.operands()) {
                const auto* const number{llvm::dyn_cast<llvm::ConstantInt>(operand)};
                if (number == nullptr || number->isZero() || llvm::isa<llvm::SwitchInst>(instruction) ||
                    place-- != 0) {
                    continue;
                }
                const auto& value{number->getValue()};
                const std::array<llvm::APInt, 4> smaller{
                    llvm::APInt{value.getBitWidth(), 0},
                    llvm::APInt{value.getBitWidth(), 1},
                    value.lshr(1),
                    value - 1};
                if (variant >= smaller.size() || !smaller.at(variant).ult(value)) {
                    return false;
                }
                operand = llvm::ConstantInt::get(number->getContext(), smaller.at(variant));
                return true;
            }
        }
    }
    return false;
}

bool DropFlags(Function& function, const std::size_t place, const std::size_t variant) {
    auto* const instruction{Nth<Instruction>(
        function, place, [](const Instruction& candidate) { return candidate.hasPoisonGeneratingFlags(); })};
    if (instruction == nullptr || variant != 0) {
        return false;
    }
    instruction->dropPoisonGeneratingFlags();
    return true;
}

std::size_t CountPlaces(const Function& function) {
    std::size_t operands{0};
    for (const auto& block : function) {
        for (const auto& instruction : block) {
            operands += 1 + instruction.getNumOperands();
        }
    }
    return operands;
}

}  // namespace

std::unique_ptr<llvm::Module> Reduce(const Function& function, const Predicate& is_interesting) {
    constexpr std::array<Simplification, 5> kSimplifications{
        FixTerminator, RemoveCase, RemoveInstruction, ShrinkConstant, DropFlags};
    constexpr std::size_t kMaxVariants{8};
    const auto name{function.getName()};
    auto best{llvm::CloneModule(*function.getParent())};
    bool has_changed{true};
    while (has_changed) {
        has_changed = false;
        for (const auto simplify : kSimplifications) {
            for (std::size_t place{0}; place < CountPlaces(*best->getFunction(name)); ++place) {
                for (std::size_t variant{0}; variant < kMaxVariants; ++variant) {
                    auto candidate{llvm::CloneModule(*best)};
                    auto& changed{*candidate->getFunction(name)};
                    if (!simplify(changed, place, variant)) {
                        continue;
                    }
                    if (llvm::verifyModule(*candidate) || !is_interesting(changed)) {
                        continue;
                    }
                    best = std::move(candidate);
                    has_changed = true;
                    variant = 0;
                }
            }
        }
    }
    return best;
}

}  // namespace tt::lint::soundness
