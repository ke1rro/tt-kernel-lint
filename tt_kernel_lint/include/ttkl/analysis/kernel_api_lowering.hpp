#pragma once

#include <array>
#include <optional>
#include <span>
#include <string_view>
#include <variant>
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

using AttributeTarget = std::variant<ExuUnit, ResourceKind>;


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
    std::vector<AttributeTarget> targets_;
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
    [[nodiscard]] std::span<const ExuStateDescriptor> ExuStates(ExuUnit unit) const;
    [[nodiscard]] std::span<const ResourceState> ResourceStates(ResourceKind resource) const;
    [[nodiscard]] AttributeTarget TargetOf(AttributeId attribute) const;

    /** Initial state: InitialExuMode() for active EXUs, InitialResourceState() for active singleton resources. */
    [[nodiscard]] FactSet InitialFacts() const;

    /** Kernel exit guards: every active EXU with dirty states must be non-dirty; singleton resources in initial state.
     */
    [[nodiscard]] std::vector<Guard> ExitGuards() const;

    /** Convenience builder assembling SolveOptions with InitialFacts() and ExitGuards(). */
    [[nodiscard]] SolveOptions MakeSolveOptions(ProcedureId root, AnchorId exit_site = 0) const;

    /** Lowers a single Instruction into EventSemantics (guards + composed Reset effects) over this schema. */
    [[nodiscard]] llvm::Expected<EventSemantics> LowerInstruction(const Instruction& instruction) const;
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
    std::vector<std::optional<InstructionId>> instruction_by_event_;

public:
    EventTranslator(const ApiFactSchema& schema, Program& program);

    /** Returns the cached EventId for `id`, lowering and appending it to `program.events` on first use. */
    [[nodiscard]] llvm::Expected<EventId> GetOrAddEvent(InstructionId id);

    /** Looks up `name` in rules_db.hpp; returns std::nullopt if it is not a recognized kernel API function. */
    [[nodiscard]] llvm::Expected<std::optional<EventId>> TryGetOrAddEvent(std::string_view name);

    /** Returns the Instruction lowered into `event`, or nullptr if `event` was not emitted by this translator. */
    [[nodiscard]] const Instruction* InstructionFor(EventId event) const noexcept;
    [[nodiscard]] std::optional<InstructionId> InstructionIdFor(EventId event) const noexcept;

    [[nodiscard]] const ApiFactSchema& schema() const noexcept { return *schema_; }
    [[nodiscard]] const Program& program() const noexcept { return *program_; }
};

}  // namespace tt::lint
