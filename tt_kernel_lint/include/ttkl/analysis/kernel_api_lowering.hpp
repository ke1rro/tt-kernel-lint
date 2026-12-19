#pragma once

#include <array>
#include <optional>
#include <vector>

#include "llvm/Support/Error.h"

#include "ttkl/analysis/fact_space.hpp"
#include "ttkl/analysis/program.hpp"
#include "ttkl/analysis/solver.hpp"
#include "ttkl/kernel_api/common.hpp"
#include "ttkl/kernel_api/rule.hpp"

namespace tt::lint {

struct ExuStateDescriptor {
    ExuModeId mode{ExuModeId::kNone};
    bool dirty{false};

    [[nodiscard]] bool operator==(const ExuStateDescriptor&) const = default;
};

class ApiFactSchema {
    struct ExuEncoding {
        std::vector<ExuStateDescriptor> states;
        std::optional<AttributeId> attribute;
    };

    struct ResourceEncoding {
        std::vector<ResourceState> states;
        std::optional<AttributeId> attribute;
    };

    FactSpace space_;
    std::array<ExuEncoding, kExuUnitCount> exus_;
    std::array<ResourceEncoding, kResourceKindCount> resources_;
    ThreadKind active_threads_{ThreadKind::kAll};

public:
    /** Builds the schema for all EXUs and singleton resources owned by `active_threads`. */
    [[nodiscard]] static llvm::Expected<ApiFactSchema> Build(ThreadKind active_threads = ThreadKind::kAll);

    [[nodiscard]] const FactSpace& space() const noexcept { return space_; }
    [[nodiscard]] ThreadKind active_threads() const noexcept { return active_threads_; }

    [[nodiscard]] std::optional<AttributeId> ExuAttribute(ExuUnit unit) const;
    [[nodiscard]] std::optional<AttributeId> ResourceAttribute(ResourceKind resource) const;
    [[nodiscard]] std::optional<StateId> FindExuState(ExuUnit unit, ExuModeId mode, bool dirty) const;
    [[nodiscard]] std::optional<StateId> FindResourceState(ResourceKind resource, ResourceState state) const;

    /** Initial state: InitialExuMode() for active EXUs, InitialResourceState() for active singleton resources. */
    [[nodiscard]] FactSet InitialFacts() const;

    /** Kernel exit guards: every active EXU with dirty states must be non-dirty; singleton resources in initial state.
     */
    [[nodiscard]] std::vector<Guard> ExitGuards() const;

    /** Convenience builder assembling SolveOptions with InitialFacts() and ExitGuards(). */
    [[nodiscard]] SolveOptions MakeSolveOptions(ProcedureId root, AnchorId exit_site) const;

    /** Lowers the base effects of an already resolved instruction. The caller must apply template selection first. */
    [[nodiscard]] llvm::Expected<EventSemantics> LowerBaseInstruction(const Instruction& instruction) const;
};

/**
 * On-demand translator that lowers kernel API Instructions into a Program's event table and caches EventIds.
 *
 * Indexes the cache directly by InstructionId (O(1)) so each instruction encountered in a kernel is lowered at most
 * once.
 */
class EventTranslator {
    const ApiFactSchema* schema_;
    Program* program_;
    std::vector<std::optional<EventId>> event_by_instruction_;

public:
    /** Both the schema and program must outlive this translator. */
    EventTranslator(const ApiFactSchema& schema, Program& program);
    EventTranslator(const ApiFactSchema&&, Program&) = delete;

    /** Caches the base effects of a resolved instruction ID in this program.
     *  Resolve template cases for the active thread before calling. A skipped case has no event.
     */
    [[nodiscard]] llvm::Expected<EventId> GetOrAddResolvedEvent(InstructionId id);
};

}  // namespace tt::lint
