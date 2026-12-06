#pragma once

#include "ttkl/analysis/fact_space.hpp"
#include "ttkl/analysis/program.hpp"

namespace tt::lint {

class LoweringManager {
    FactSpace fact_space_;
    Program program_;
};

}  // namespace tt::lint
