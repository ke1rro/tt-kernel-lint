#pragma once

#include <compare>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

#include "llvm/Support/Error.h"

#include "ttkl/analysis/fact_space.hpp"
#include "ttkl/analysis/program.hpp"

namespace tt::lint {

inline constexpr EventId kKernelExit{std::numeric_limits<EventId>::max()};

struct SiteKey {
    AnchorId site{};
    AnchorId reported_site{};
    EventId event{};

    [[nodiscard]] auto operator<=>(const SiteKey&) const = default;
};

struct SiteState {
    FactSet facts;
    SiteKey key;
};

enum class Severity : std::uint8_t {
    kPossible,
    kDefinite,
};

struct Finding {
    FactSet rejected_states;
    FactSet active_states;
    std::vector<AnchorId> origins;
    std::vector<SiteKey> sites;
    EventId event{};
    AttributeId attribute{};
    Severity severity{};
    bool from_initial_state{};
};

struct SolveOptions {
    FactSet initial;
    std::vector<Guard> exit_guards;
    ProcedureId root{};
    AnchorId exit_site{};
};

struct Solution {
    std::vector<SiteState> sites;
    std::vector<Finding> findings;
    std::optional<FactSet> exit_facts;
};

[[nodiscard]] llvm::Expected<Solution> Solve(
    const Program& program, const FactSpace& space, const SolveOptions& options);

}  // namespace tt::lint
