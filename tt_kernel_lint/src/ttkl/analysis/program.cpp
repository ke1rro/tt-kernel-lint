#include "ttkl/analysis/program.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <variant>

#include "llvm/ADT/BitVector.h"
#include "llvm/Support/Error.h"

#include "ttkl/analysis/fact_space.hpp"

#include "error_util.hpp"

namespace tt::lint {
namespace {

[[nodiscard]] llvm::Error VerifyEvent(const EventSemantics& event, const FactSpace& space, llvm::BitVector& guarded) {
    if (event.effect.gen.size() != space.size() || event.effect.keep.size() != space.size()) {
        return MakeError("event '{0}': its effect does not match the fact space", event.name);
    }
    guarded.reset();
    for (const Guard& guard : event.guards) {
        if (llvm::Error error{VerifyGuard(guard, space)}) {
            return MakeError("event '{0}': {1}", event.name, llvm::toString(std::move(error)));
        }
        if (guarded.test(guard.attribute)) {
            return MakeError(
                "event '{0}': two guards on attribute '{1}'", event.name, space.attribute_name(guard.attribute));
        }
        guarded.set(guard.attribute);
    }
    return llvm::Error::success();
}

[[nodiscard]] llvm::Error VerifyNode(const Node& node, const Program& program, const Procedure& procedure) {
    if (const auto* const event{std::get_if<EventNode>(&node)}) {
        if (event->event >= program.events.size() || event->site >= program.anchors.size()) {
            return MakeError("procedure '{0}': an event node refers to a missing event or anchor", procedure.name);
        }
        return llvm::Error::success();
    }
    const auto& call{std::get<CallNode>(node)};
    if (call.callee >= program.procedures.size() || call.site >= program.anchors.size()) {
        return MakeError("procedure '{0}': a call refers to a missing procedure or anchor", procedure.name);
    }
    return llvm::Error::success();
}

[[nodiscard]] llvm::Error VerifyProcedure(const Procedure& procedure, const Program& program) {
    const std::size_t block_count{procedure.blocks.size()};
    if (block_count == 0) {
        return MakeError("procedure '{0}' has no blocks", procedure.name);
    }
    if (procedure.entry >= block_count || procedure.exit >= block_count) {
        return MakeError("procedure '{0}': its entry or exit block is out of range", procedure.name);
    }
    for (const Block& block : procedure.blocks) {
        for (const BlockId predecessor : block.predecessors) {
            if (predecessor >= block_count) {
                return MakeError("procedure '{0}': a predecessor is out of range", procedure.name);
            }
            if (predecessor == procedure.exit) {
                return MakeError("procedure '{0}': its exit block has a successor", procedure.name);
            }
        }
        for (const Node& node : block.nodes) {
            if (llvm::Error error{VerifyNode(node, program, procedure)}) {
                return error;
            }
        }
    }
    return llvm::Error::success();
}

}  // namespace

llvm::Error VerifyGuard(const Guard& guard, const FactSpace& space) {
    if (guard.attribute >= space.attribute_count()) {
        return MakeError("a guard refers to a missing attribute");
    }
    if (guard.accepted.size() != space.size()) {
        return MakeError("a guard does not match the fact space");
    }
    const int first{guard.accepted.find_first()};
    if (first < 0) {
        return MakeError("the guard on '{0}' accepts no state", space.attribute_name(guard.attribute));
    }
    const std::uint32_t begin{space.Bit(guard.attribute, 0)};
    const auto end{begin + static_cast<std::uint32_t>(space.state_count(guard.attribute))};
    if (static_cast<std::uint32_t>(first) < begin || static_cast<std::uint32_t>(guard.accepted.find_last()) >= end) {
        return MakeError(
            "the guard on '{0}' accepts states of other attributes", space.attribute_name(guard.attribute));
    }
    return llvm::Error::success();
}

llvm::Error VerifyProgram(const Program& program, const FactSpace& space) {
    if (program.procedures.empty()) {
        return MakeError("the program has no procedures");
    }
    llvm::BitVector guarded{static_cast<unsigned>(space.attribute_count())};
    for (const EventSemantics& event : program.events) {
        if (llvm::Error error{VerifyEvent(event, space, guarded)}) {
            return error;
        }
    }
    for (const Procedure& procedure : program.procedures) {
        if (llvm::Error error{VerifyProcedure(procedure, program)}) {
            return error;
        }
    }
    return llvm::Error::success();
}

}  // namespace tt::lint
