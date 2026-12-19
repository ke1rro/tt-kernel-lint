#pragma once

#include <initializer_list>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "llvm/Support/Error.h"

#include "ttkl/analysis/fact_space.hpp"
#include "ttkl/analysis/program.hpp"
#include "ttkl/analysis/solver.hpp"
#include "ttkl/analysis/transfer_function.hpp"

#include "program_builder.hpp"

namespace tt::lint::test {

inline constexpr StateId kFpuNone{0};
inline constexpr StateId kFpuAdd{1};
inline constexpr StateId kFpuMul{2};
inline constexpr StateId kDstFree{0};
inline constexpr StateId kDstHeld{1};

class MiniComputeSpec : public ::testing::Test {
protected:
    ProgramBuilder builder_;
    FactSpace space_;
    EventId add_init_{};
    EventId mul_init_{};
    EventId add_tiles_{};
    EventId acquire_{};
    EventId commit_{};
    AttributeId fpu_{};
    AttributeId dst_{};

    void SetUp() override {
        fpu_ = llvm::cantFail(space_.AddAttribute("fpu", {"none", "add", "mul"}));
        dst_ = llvm::cantFail(space_.AddAttribute("dst", {"free", "held"}));
        add_init_ = builder_.AddEvent(EventSemantics{Reset(space_, fpu_, kFpuAdd), "add_init", {}});
        mul_init_ = builder_.AddEvent(EventSemantics{Reset(space_, fpu_, kFpuMul), "mul_init", {}});
        add_tiles_ = builder_.AddEvent(EventSemantics{Identity(space_), "add_tiles", {Accept(fpu_, {kFpuAdd})}});
        acquire_ = builder_.AddEvent(
            EventSemantics{Reset(space_, dst_, kDstHeld), "tile_regs_acquire", {Accept(dst_, {kDstFree})}});
        commit_ = builder_.AddEvent(
            EventSemantics{Reset(space_, dst_, kDstFree), "tile_regs_commit", {Accept(dst_, {kDstHeld})}});
    }

    [[nodiscard]] Guard Accept(AttributeId attribute, std::initializer_list<StateId> states) const {
        Guard guard{space_.Empty(), attribute};
        for (const StateId state : states) {
            guard.accepted.set(space_.Bit(attribute, state));
        }
        return guard;
    }

    [[nodiscard]] SolveOptions Options(ProcedureId root) const {
        FactSet initial{space_.Singleton(fpu_, kFpuNone)};
        initial |= space_.Singleton(dst_, kDstFree);
        return SolveOptions{std::move(initial), {}, root, 0};
    }

    [[nodiscard]] Solution SolveOk(const SolveOptions& options) const {
        llvm::Expected<Solution> solution{Solve(builder_.program(), space_, options)};
        if (!solution) {
            ADD_FAILURE() << llvm::toString(solution.takeError());
            return {};
        }
        return std::move(*solution);
    }

    [[nodiscard]] std::vector<StateId> States(const FactSet& facts, AttributeId attribute) const {
        return space_.States(facts, attribute);
    }
};

}  // namespace tt::lint::test
