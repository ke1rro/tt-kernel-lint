#pragma once

#include <cstddef>
#include <string>
#include <utility>

#include "ttkl/analysis/program.hpp"

namespace tt::lint::test {

/** Builds Programs for tests */
class ProgramBuilder {
    Program program_;

public:
    EventId AddEvent(EventSemantics event) {
        program_.events.push_back(std::move(event));
        return static_cast<EventId>(program_.events.size() - 1);
    }

    ProcedureId AddProcedure(std::string name, std::size_t block_count, bool is_implementation = false) {
        Procedure procedure;
        procedure.name = std::move(name);
        procedure.blocks.resize(block_count);
        procedure.exit = static_cast<BlockId>(block_count - 1);
        procedure.is_implementation = is_implementation;
        program_.procedures.push_back(std::move(procedure));
        return static_cast<ProcedureId>(program_.procedures.size() - 1);
    }

    void AddEdge(ProcedureId procedure, BlockId from, BlockId to) {
        program_.procedures.at(procedure).blocks.at(to).predecessors.push_back(from);
    }

    AnchorId AddEventNode(ProcedureId procedure, BlockId block, EventId event, std::string anchor) {
        const AnchorId site{AddAnchor(std::move(anchor))};
        program_.procedures.at(procedure).blocks.at(block).nodes.emplace_back(EventNode{event, site});
        return site;
    }

    AnchorId AddCall(ProcedureId procedure, BlockId block, ProcedureId callee, std::string anchor) {
        const AnchorId site{AddAnchor(std::move(anchor))};
        program_.procedures.at(procedure).blocks.at(block).nodes.emplace_back(CallNode{callee, site});
        return site;
    }

    AnchorId AddAnchor(std::string anchor) {
        program_.anchors.push_back(std::move(anchor));
        return static_cast<AnchorId>(program_.anchors.size() - 1);
    }

    [[nodiscard]] const Program& program() const noexcept { return program_; }
    [[nodiscard]] Program& program() noexcept { return program_; }
};

}  // namespace tt::lint::test
