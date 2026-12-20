#pragma once

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

#include "llvm/Support/Error.h"

#include "ttkl/analysis/fact_space.hpp"
#include "ttkl/analysis/transfer_function.hpp"

namespace tt::lint {

using ProcedureId = std::uint32_t;
using BlockId = std::uint32_t;
using EventId = std::uint32_t;
using AnchorId = std::uint32_t;

struct Guard {
    FactSet accepted;
    AttributeId attribute{};
};

struct EventSemantics {
    TransferFunction effect;
    std::string name;
    std::vector<Guard> guards;
};

// TODO: The target fields have asymmetric names. EventNode::event indexes Program::events,
// and CallNode::callee indexes Program::procedures. Both use site to index Program::anchors.
struct EventNode {
    EventId event{};
    AnchorId site{};
};

struct CallNode {
    ProcedureId callee{};
    AnchorId site{};
};

using Node = std::variant<EventNode, CallNode>;

struct Block {
    std::vector<Node> nodes;
    std::vector<BlockId> predecessors;
};

struct Procedure {
    std::string name;
    std::vector<Block> blocks;
    BlockId entry{};
    BlockId exit{};
    bool is_implementation{};
};

struct Program {
    std::vector<Procedure> procedures;
    std::vector<EventSemantics> events;
    std::vector<std::string> anchors;
};

[[nodiscard]] llvm::Error VerifyProgram(const Program& program, const FactSpace& space);
[[nodiscard]] llvm::Error VerifyGuard(const Guard& guard, const FactSpace& space);

}  // namespace tt::lint
