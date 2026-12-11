#include "ttkl/analysis/kernel_api_lowering.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "llvm/Support/Error.h"

#include "ttkl/analysis/fact_space.hpp"
#include "ttkl/analysis/program.hpp"
#include "ttkl/analysis/solver.hpp"
#include "ttkl/analysis/transfer_function.hpp"
#include "ttkl/kernel_api/common.hpp"
#include "ttkl/kernel_api/rule.hpp"
#include "ttkl/kernel_api/rules_db.hpp"

#include "error_util.hpp"

namespace tt::lint {
namespace {

[[nodiscard]] constexpr std::size_t ExuIndex(const ExuUnit unit) noexcept { return static_cast<std::size_t>(unit); }

[[nodiscard]] constexpr std::size_t ResourceIndex(const ResourceKind resource) noexcept {
    return static_cast<std::size_t>(resource);
}

[[nodiscard]] constexpr ThreadKind OwnerThreads(const ExuUnit unit) noexcept {
    switch (unit) {
        case ExuUnit::kUnpack: return ThreadKind::kUnpack;
        case ExuUnit::kFpu:
        case ExuUnit::kSfpu: return ThreadKind::kMath;
        case ExuUnit::kPack:
        case ExuUnit::kSfpuPack: return ThreadKind::kPack;
        case ExuUnit::kNocRdState:
        case ExuUnit::kNocWrState:
        case ExuUnit::kNocInlineState: return ThreadKind::kDm;
        case ExuUnit::kCount: break;
    }
    return ThreadKind::kNone;
}

[[nodiscard]] constexpr ThreadKind OwnerThreads(const ResourceKind resource) noexcept {
    switch (resource) {
        case ResourceKind::kDstMath: return ThreadKind::kUnpack | ThreadKind::kMath;
        case ResourceKind::kDstPack: return ThreadKind::kPack;
        case ResourceKind::kDestAcc: return ThreadKind::kAllCompute;
        case ResourceKind::kCbIn:
        case ResourceKind::kCbOut:
        case ResourceKind::kNocRd:
        case ResourceKind::kNocWr:
        case ResourceKind::kNocAtomic:
        case ResourceKind::kCount: break;
    }
    return ThreadKind::kNone;
}

[[nodiscard]] std::string FormatExuStateName(const ExuStateDescriptor descriptor) {
    std::string name{ExuModeName(descriptor.mode)};
    if (descriptor.dirty) {
        name += " [dirty]";
    }
    return name;
}

[[nodiscard]] std::vector<ExuStateDescriptor> CollectExuStates(const ExuUnit unit) {
    std::vector<ExuStateDescriptor> states;
    if (IsComputeExu(unit)) {
        states.push_back(ExuStateDescriptor{ExuModeId::kUninit, false});
    }
    states.push_back(ExuStateDescriptor{ExuModeId::kIdle, false});

    for (const Instruction& instruction : kInstructions) {
        for (const ExuTransition& transition : instruction.exu) {
            if (transition.unit != unit || transition.set == ExuModeId::kNone) {
                continue;
            }
            states.push_back(ExuStateDescriptor{transition.set, transition.dirty});
        }
    }

    auto order = [](const ExuStateDescriptor left, const ExuStateDescriptor right) {
        return std::tuple{static_cast<std::uint16_t>(left.mode), left.dirty} <
               std::tuple{static_cast<std::uint16_t>(right.mode), right.dirty};
    };
    std::sort(states.begin(), states.end(), order);
    states.erase(std::unique(states.begin(), states.end()), states.end());
    return states;
}

[[nodiscard]] std::vector<ResourceState> CollectResourceStates(const ResourceKind resource) {
    std::vector<ResourceState> states{InitialResourceState(resource)};
    for (const Instruction& instruction : kInstructions) {
        for (const ResourceTransition& transition : instruction.resources) {
            if (transition.resource != resource) {
                continue;
            }
            if (transition.require != ResourceState::kNone) {
                states.push_back(transition.require);
            }
            if (transition.set != ResourceState::kNone) {
                states.push_back(transition.set);
            }
        }
    }
    std::sort(states.begin(), states.end());
    states.erase(std::unique(states.begin(), states.end()), states.end());
    return states;
}

}  // namespace

llvm::Expected<ApiFactSchema> ApiFactSchema::Build(const ThreadKind active_threads) {
    if (active_threads == ThreadKind::kNone) {
        return MakeError("active_threads must select at least one thread");
    }

    ApiFactSchema schema;
    schema.active_threads_ = active_threads;

    for (std::size_t index{0}; index < kExuUnitCount; ++index) {
        const auto unit{static_cast<ExuUnit>(index)};
        if (!HasThread(active_threads, OwnerThreads(unit))) {
            continue;
        }
        std::vector<ExuStateDescriptor> states{CollectExuStates(unit)};
        std::vector<std::string> names;
        names.reserve(states.size());
        for (const ExuStateDescriptor descriptor : states) {
            names.push_back(FormatExuStateName(descriptor));
        }
        llvm::Expected<AttributeId> attribute{
            schema.space_.AddAttribute(std::string{ToString(unit)}, std::move(names))};
        if (!attribute) {
            return attribute.takeError();
        }
        schema.exus_[index] = ExuEncoding{std::move(states), *attribute};
        schema.targets_.emplace_back(unit);
    }

    for (std::size_t index{0}; index < kResourceKindCount; ++index) {
        const auto resource{static_cast<ResourceKind>(index)};
        // Per-key resources (cb_in, cb_out, noc_rd, noc_wr, noc_atomic) require per-key/interval tracking.
        if (IsPerKeyResource(resource) || !HasThread(active_threads, OwnerThreads(resource))) {
            continue;
        }
        std::vector<ResourceState> states{CollectResourceStates(resource)};
        std::vector<std::string> names;
        names.reserve(states.size());
        for (const ResourceState state : states) {
            names.emplace_back(ToString(state));
        }
        llvm::Expected<AttributeId> attribute{
            schema.space_.AddAttribute(std::string{ToString(resource)}, std::move(names))};
        if (!attribute) {
            return attribute.takeError();
        }
        schema.resources_[index] = ResourceEncoding{std::move(states), *attribute};
        schema.targets_.emplace_back(resource);
    }

    return schema;
}

std::optional<AttributeId> ApiFactSchema::ExuAttribute(const ExuUnit unit) const {
    return exus_.at(ExuIndex(unit)).attribute;
}

std::optional<AttributeId> ApiFactSchema::ResourceAttribute(const ResourceKind resource) const {
    return resources_.at(ResourceIndex(resource)).attribute;
}

std::optional<StateId> ApiFactSchema::FindExuState(const ExuUnit unit, const ExuModeId mode, const bool dirty) const {
    const std::vector<ExuStateDescriptor>& states{exus_.at(ExuIndex(unit)).states};
    const ExuStateDescriptor wanted{mode, dirty};
    for (std::size_t index{0}; index < states.size(); ++index) {
        if (states[index] == wanted) {
            return static_cast<StateId>(index);
        }
    }
    return std::nullopt;
}

std::optional<StateId> ApiFactSchema::FindResourceState(const ResourceKind resource, const ResourceState state) const {
    const std::vector<ResourceState>& states{resources_.at(ResourceIndex(resource)).states};
    for (std::size_t index{0}; index < states.size(); ++index) {
        if (states[index] == state) {
            return static_cast<StateId>(index);
        }
    }
    return std::nullopt;
}

std::span<const ExuStateDescriptor> ApiFactSchema::ExuStates(const ExuUnit unit) const {
    return exus_.at(ExuIndex(unit)).states;
}

std::span<const ResourceState> ApiFactSchema::ResourceStates(const ResourceKind resource) const {
    return resources_.at(ResourceIndex(resource)).states;
}

AttributeTarget ApiFactSchema::TargetOf(const AttributeId attribute) const { return targets_.at(attribute); }

FactSet ApiFactSchema::InitialFacts() const {
    FactSet initial{space_.Empty()};
    for (std::size_t index{0}; index < kExuUnitCount; ++index) {
        const auto unit{static_cast<ExuUnit>(index)};
        const std::optional<AttributeId> attribute{exus_[index].attribute};
        if (!attribute) {
            continue;
        }
        const std::optional<StateId> state{FindExuState(unit, InitialExuMode(unit), false)};
        if (state) {
            initial.set(space_.Bit(*attribute, *state));
        }
    }
    for (std::size_t index{0}; index < kResourceKindCount; ++index) {
        const auto resource{static_cast<ResourceKind>(index)};
        const std::optional<AttributeId> attribute{resources_[index].attribute};
        if (!attribute) {
            continue;
        }
        const std::optional<StateId> state{FindResourceState(resource, InitialResourceState(resource))};
        if (state) {
            initial.set(space_.Bit(*attribute, *state));
        }
    }
    return initial;
}

std::vector<Guard> ApiFactSchema::ExitGuards() const {
    std::vector<Guard> guards;
    for (std::size_t index{0}; index < kExuUnitCount; ++index) {
        const ExuEncoding& encoding{exus_[index]};
        if (!encoding.attribute) {
            continue;
        }
        FactSet accepted{space_.Empty()};
        bool has_dirty{false};
        for (std::size_t state{0}; state < encoding.states.size(); ++state) {
            if (encoding.states[state].dirty) {
                has_dirty = true;
            } else {
                accepted.set(space_.Bit(*encoding.attribute, static_cast<StateId>(state)));
            }
        }
        // Only emit an exit guard if this EXU has at least one dirty state that can fail it.
        if (has_dirty) {
            guards.push_back(Guard{std::move(accepted), *encoding.attribute});
        }
    }

    for (std::size_t index{0}; index < kResourceKindCount; ++index) {
        const auto resource{static_cast<ResourceKind>(index)};
        const std::optional<AttributeId> attribute{resources_[index].attribute};
        if (!attribute) {
            continue;
        }
        const std::optional<StateId> state{FindResourceState(resource, InitialResourceState(resource))};
        if (state) {
            guards.push_back(Guard{space_.Singleton(*attribute, *state), *attribute});
        }
    }
    return guards;
}

SolveOptions ApiFactSchema::MakeSolveOptions(const ProcedureId root, const AnchorId exit_site) const {
    return SolveOptions{InitialFacts(), ExitGuards(), root, exit_site};
}

llvm::Expected<EventSemantics> ApiFactSchema::LowerInstruction(const Instruction& instruction) const {
    EventSemantics event{Identity(space_), std::string{instruction.name}, {}};
    if (!instruction.RunsOnThread(active_threads_)) {
        return event;
    }

    for (const ExuTransition& transition : instruction.exu) {
        const ExuEncoding& encoding{exus_.at(ExuIndex(transition.unit))};
        if (!encoding.attribute) {
            continue;
        }
        const AttributeId attribute{*encoding.attribute};

        if (!transition.require.empty()) {
            FactSet accepted{space_.Empty()};
            std::size_t match_count{0};
            for (std::size_t state{0}; state < encoding.states.size(); ++state) {
                const ExuStateDescriptor descriptor{encoding.states[state]};
                if (transition.Matches(descriptor.mode, descriptor.dirty)) {
                    accepted.set(space_.Bit(attribute, static_cast<StateId>(state)));
                    ++match_count;
                }
            }
            if (match_count == 0) {
                return MakeError(
                    "instruction '{0}': EXU '{1}' guard matches no encoded state",
                    instruction.name,
                    ToString(transition.unit));
            }
            // Skip tautological guards (e.g., `[uninit, started]`) that accept every state of the attribute.
            if (match_count < encoding.states.size()) {
                event.guards.push_back(Guard{std::move(accepted), attribute});
            }
        }

        if (transition.set != ExuModeId::kNone) {
            const std::optional<StateId> target{FindExuState(transition.unit, transition.set, transition.dirty)};
            if (!target) {
                return MakeError(
                    "instruction '{0}': EXU '{1}' target state '{2}' (dirty={3}) is not encoded",
                    instruction.name,
                    ToString(transition.unit),
                    ExuModeName(transition.set),
                    transition.dirty);
            }
            ComposeInPlace(event.effect, Reset(space_, attribute, *target));
        }
    }

    for (const ResourceTransition& transition : instruction.resources) {
        const ResourceEncoding& encoding{resources_.at(ResourceIndex(transition.resource))};
        if (!encoding.attribute) {
            continue;
        }
        const AttributeId attribute{*encoding.attribute};

        if (transition.require != ResourceState::kNone) {
            const std::optional<StateId> required{FindResourceState(transition.resource, transition.require)};
            if (!required) {
                return MakeError(
                    "instruction '{0}': resource '{1}' required state '{2}' is not encoded",
                    instruction.name,
                    ToString(transition.resource),
                    ToString(transition.require));
            }
            event.guards.push_back(Guard{space_.Singleton(attribute, *required), attribute});
        }

        if (transition.set != ResourceState::kNone) {
            const std::optional<StateId> target{FindResourceState(transition.resource, transition.set)};
            if (!target) {
                return MakeError(
                    "instruction '{0}': resource '{1}' target state '{2}' is not encoded",
                    instruction.name,
                    ToString(transition.resource),
                    ToString(transition.set));
            }
            ComposeInPlace(event.effect, Reset(space_, attribute, *target));
        }
    }

    return event;
}

EventTranslator::EventTranslator(const ApiFactSchema& schema, Program& program) :
    schema_{&schema},
    program_{&program},
    event_by_instruction_(kInstructionCount, std::nullopt),
    instruction_by_event_(program.events.size(), std::nullopt) {}

llvm::Expected<EventId> EventTranslator::GetOrAddEvent(const InstructionId id) {
    if (id >= kInstructionCount) {
        return MakeError("instruction id {0} is out of range", id);
    }
    if (const std::optional<EventId> cached{event_by_instruction_[id]}) {
        return *cached;
    }
    llvm::Expected<EventSemantics> lowered{schema_->LowerInstruction(InstructionAt(id))};
    if (!lowered) {
        return lowered.takeError();
    }
    const auto event_id{static_cast<EventId>(program_->events.size())};
    program_->events.push_back(std::move(*lowered));
    event_by_instruction_[id] = event_id;
    instruction_by_event_.resize(program_->events.size(), std::nullopt);
    instruction_by_event_[event_id] = id;
    return event_id;
}

llvm::Expected<std::optional<EventId>> EventTranslator::TryGetOrAddEvent(const std::string_view name) {
    const Instruction* const instruction{FindInstruction(name)};
    if (instruction == nullptr) {
        return std::optional<EventId>{std::nullopt};
    }
    const auto id{static_cast<InstructionId>(instruction - kInstructions.data())};
    llvm::Expected<EventId> event_id{GetOrAddEvent(id)};
    if (!event_id) {
        return event_id.takeError();
    }
    return std::optional<EventId>{*event_id};
}

const Instruction* EventTranslator::InstructionFor(const EventId event) const noexcept {
    const std::optional<InstructionId> id{InstructionIdFor(event)};
    return id ? &InstructionAt(*id) : nullptr;
}

std::optional<InstructionId> EventTranslator::InstructionIdFor(const EventId event) const noexcept {
    if (event >= instruction_by_event_.size()) {
        return std::nullopt;
    }
    return instruction_by_event_[event];
}

}  // namespace tt::lint
