#pragma once

#include <vector>

#include "ttkl/analysis/fact_space.hpp"
#include "ttkl/analysis/program.hpp"

namespace tt::lint {

class LoweringManager {
    friend class InitializationChecker;

    FactSpace fact_space_;
    FactSet initial_facts_;
    Program program_;
    std::vector<ProcedureId> roots_;

public:
    LoweringManager();

    [[nodiscard]] const FactSpace& fact_space() const noexcept { return fact_space_; }
    [[nodiscard]] const FactSet& initial_facts() const noexcept { return initial_facts_; }
    [[nodiscard]] const Program& program() const noexcept { return program_; }
    [[nodiscard]] const std::vector<ProcedureId>& roots() const noexcept { return roots_; }
};

}  // namespace tt::lint
