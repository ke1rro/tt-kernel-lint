#include "ttkl/analysis/solver.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/GraphTraits.h"
#include "llvm/ADT/SCCIterator.h"
#include "llvm/Support/Error.h"

#include "ttkl/analysis/fact_space.hpp"
#include "ttkl/analysis/program.hpp"
#include "ttkl/analysis/transfer_function.hpp"

#include "error_util.hpp"

namespace tt::lint {
namespace {

constexpr std::uint32_t kUnreachable{std::numeric_limits<std::uint32_t>::max()};
constexpr std::uint32_t kNoSlot{std::numeric_limits<std::uint32_t>::max()};

using UseMap = std::map<SiteKey, TransferFunction>;

struct CallGraphNode {
    std::vector<const CallGraphNode*> callees;
    ProcedureId procedure{};
};

class CallGraph {
    std::vector<CallGraphNode> nodes_;
    const CallGraphNode* root_{nullptr};

public:
    CallGraph(const Program& program, const ProcedureId root) :
        nodes_(program.procedures.size()), root_{&nodes_.at(root)} {
        for (std::size_t caller{0}; caller < program.procedures.size(); ++caller) {
            CallGraphNode& node{nodes_[caller]};
            node.procedure = static_cast<ProcedureId>(caller);
            for (const Block& block : program.procedures[caller].blocks) {
                for (const Node& statement : block.nodes) {
                    if (const auto* const call{std::get_if<CallNode>(&statement)}) {
                        node.callees.push_back(&nodes_[call->callee]);
                    }
                }
            }
        }
    }
    CallGraph(const CallGraph&) = delete;
    CallGraph(CallGraph&&) = delete;
    CallGraph& operator=(const CallGraph&) = delete;
    CallGraph& operator=(CallGraph&&) = delete;
    ~CallGraph() = default;

    [[nodiscard]] const CallGraphNode* root() const noexcept { return root_; }
};

}  // namespace
}  // namespace tt::lint

namespace llvm {

template <>
struct GraphTraits<const tt::lint::CallGraph*> {
    using NodeRef = const tt::lint::CallGraphNode*;
    using ChildIteratorType = std::vector<NodeRef>::const_iterator;

    static NodeRef getEntryNode(const tt::lint::CallGraph* const graph) { return graph->root(); }
    static ChildIteratorType child_begin(const NodeRef node) { return node->callees.cbegin(); }
    static ChildIteratorType child_end(const NodeRef node) { return node->callees.cend(); }
};

}  // namespace llvm

namespace tt::lint {
namespace {

struct BlockOrder {
    std::vector<std::vector<BlockId>> successors;
    std::vector<BlockId> reverse_post_order;
    std::vector<std::uint32_t> position;
};

[[nodiscard]] BlockOrder OrderBlocks(const Procedure& procedure) {
    const std::size_t block_count{procedure.blocks.size()};
    BlockOrder order;
    order.successors.resize(block_count);
    for (std::size_t block{0}; block < block_count; ++block) {
        for (const BlockId predecessor : procedure.blocks[block].predecessors) {
            order.successors[predecessor].push_back(static_cast<BlockId>(block));
        }
    }

    std::vector<bool> visited(block_count, false);
    std::vector<std::pair<BlockId, std::size_t>> stack{{procedure.entry, 0}};
    visited[procedure.entry] = true;
    while (!stack.empty()) {
        auto& [block, next_successor] = stack.back();
        const std::vector<BlockId>& successors{order.successors[block]};
        if (next_successor < successors.size()) {
            const BlockId successor{successors[next_successor]};
            ++next_successor;
            if (!visited[successor]) {
                visited[successor] = true;
                stack.emplace_back(successor, 0);
            }
            continue;
        }
        order.reverse_post_order.push_back(block);
        stack.pop_back();
    }
    std::reverse(order.reverse_post_order.begin(), order.reverse_post_order.end());

    order.position.assign(block_count, kUnreachable);
    for (std::size_t position{0}; position < order.reverse_post_order.size(); ++position) {
        order.position[order.reverse_post_order[position]] = static_cast<std::uint32_t>(position);
    }
    return order;
}

class NodeNumbering {
    std::vector<std::uint32_t> first_block_;
    std::vector<std::uint32_t> first_node_;
    std::uint32_t count_{};

public:
    explicit NodeNumbering(const Program& program) {
        first_block_.reserve(program.procedures.size());
        for (const Procedure& procedure : program.procedures) {
            first_block_.push_back(static_cast<std::uint32_t>(first_node_.size()));
            for (const Block& block : procedure.blocks) {
                first_node_.push_back(count_);
                count_ += static_cast<std::uint32_t>(block.nodes.size());
            }
        }
    }

    [[nodiscard]] std::uint32_t FirstNode(const ProcedureId procedure, const BlockId block) const {
        return first_node_[first_block_[procedure] + block];
    }
    [[nodiscard]] std::uint32_t count() const noexcept { return count_; }
};

struct ProgramLayout {
    std::vector<BlockOrder> orders;
    NodeNumbering numbering;
};

[[nodiscard]] ProgramLayout BuildLayout(const Program& program) {
    std::vector<BlockOrder> orders;
    orders.reserve(program.procedures.size());
    for (const Procedure& procedure : program.procedures) {
        orders.push_back(OrderBlocks(procedure));
    }
    return ProgramLayout{std::move(orders), NodeNumbering{program}};
}

template <typename Visit>
void ForEachEventNode(const Program& program, const NodeNumbering& numbering, const Visit& visit) {
    for (std::size_t procedure{0}; procedure < program.procedures.size(); ++procedure) {
        const std::vector<Block>& blocks{program.procedures[procedure].blocks};
        for (std::size_t block{0}; block < blocks.size(); ++block) {
            const std::uint32_t first{
                numbering.FirstNode(static_cast<ProcedureId>(procedure), static_cast<BlockId>(block))};
            const std::vector<Node>& nodes{blocks[block].nodes};
            for (std::size_t index{0}; index < nodes.size(); ++index) {
                if (const auto* const event{std::get_if<EventNode>(&nodes[index])}) {
                    visit(first + static_cast<std::uint32_t>(index), *event);
                }
            }
        }
    }
}

template <typename Visit>
void ForEachState(const FactSpace& space, const FactSet& facts, const AttributeId attribute, const Visit& visit) {
    const std::uint32_t begin{space.Bit(attribute, 0)};
    const std::size_t count{space.state_count(attribute)};
    for (std::size_t state{0}; state < count; ++state) {
        if (facts.test(begin + static_cast<std::uint32_t>(state))) {
            visit(static_cast<StateId>(state));
        }
    }
}

[[nodiscard]] bool AddUse(UseMap& uses, const SiteKey& key, const TransferFunction& prefix) {
    const auto [entry, inserted] = uses.try_emplace(key, prefix);
    if (inserted) {
        return true;
    }
    if (IsBelow(prefix, entry->second)) {
        return false;
    }
    JoinInPlace(entry->second, prefix);
    return true;
}

struct ProcedureResult {
    UseMap uses;
    MaybeTransfer summary;
    std::vector<MaybeTransfer> in;
    std::vector<MaybeTransfer> out;
};

struct CoreSolution {
    std::vector<SiteState> sites;
    std::optional<FactSet> exit_facts;
};

class CoreSolver {
    TransferFunction identity_;
    TransferFunction in_;
    TransferFunction out_;
    TransferFunction state_;
    TransferFunction lifted_;
    std::vector<ProcedureResult> results_;
    std::span<const TransferFunction* const> effects_;
    const Program& program_;
    const ProgramLayout& layout_;

public:
    CoreSolver(
        const Program& program,
        const ProgramLayout& layout,
        const std::span<const TransferFunction* const> effects,
        const FactSpace& space) :
        identity_{Identity(space)},
        results_(program.procedures.size()),
        effects_{effects},
        program_{program},
        layout_{layout} {}
    CoreSolver(const CoreSolver&) = delete;
    CoreSolver(CoreSolver&&) = delete;
    CoreSolver& operator=(const CoreSolver&) = delete;
    CoreSolver& operator=(CoreSolver&&) = delete;
    ~CoreSolver() = default;

    [[nodiscard]] llvm::Expected<CoreSolution> Run(
        const CallGraph& graph, const ProcedureId root, const FactSet& initial) {
        for (auto component{llvm::scc_begin(&graph)}; !component.isAtEnd(); ++component) {
            const bool recursive{component.hasCycle()};
            for (bool changed{true}; changed;) {
                changed = false;
                for (const CallGraphNode* const node : *component) {
                    llvm::Expected<bool> node_changed{Analyze(node->procedure)};
                    if (!node_changed) {
                        return node_changed.takeError();
                    }
                    changed = *node_changed || changed;
                }
                changed = changed && recursive;
            }
        }

        const ProcedureResult& root_result{results_[root]};
        CoreSolution solution;
        solution.sites.reserve(root_result.uses.size());
        for (const auto& [key, prefix] : root_result.uses) {
            solution.sites.push_back(SiteState{Apply(prefix, initial), key});
        }
        if (root_result.summary) {
            solution.exit_facts = Apply(*root_result.summary, initial);
        }
        return solution;
    }

private:
    [[nodiscard]] bool ApplyNode(TransferFunction& state, const Node& node, const std::uint32_t node_index) const {
        if (std::holds_alternative<EventNode>(node)) {
            ComposeInPlace(state, *effects_[node_index]);
            return true;
        }
        const MaybeTransfer& summary{results_[std::get<CallNode>(node).callee].summary};
        if (!summary) {
            return false;
        }
        ComposeInPlace(state, *summary);
        return true;
    }

    [[nodiscard]] static llvm::Expected<bool> Store(
        MaybeTransfer& stored, const bool reachable, TransferFunction& value, const Procedure& procedure) {
        if (!reachable) {
            if (!stored) {
                return false;
            }
            return MakeError("the analysis of '{0}' is not monotone", procedure.name);
        }
        if (!stored) {
            stored.emplace(value);
            return true;
        }
        if (*stored == value) {
            return false;
        }
        if (!IsBelow(*stored, value)) {
            return MakeError("the analysis of '{0}' is not monotone", procedure.name);
        }
        std::swap(*stored, value);
        return true;
    }

    [[nodiscard]] llvm::Expected<bool> UpdateBlock(const ProcedureId id, const BlockId block_id) {
        const Procedure& procedure{program_.procedures[id]};
        const std::vector<Node>& nodes{procedure.blocks[block_id].nodes};
        ProcedureResult& result{results_[id]};

        bool reachable{false};
        if (block_id == procedure.entry) {
            in_ = identity_;
            reachable = true;
        }
        for (const BlockId predecessor : procedure.blocks[block_id].predecessors) {
            const MaybeTransfer& predecessor_out{result.out[predecessor]};
            if (!predecessor_out) {
                continue;
            }
            if (reachable) {
                JoinInPlace(in_, *predecessor_out);
            } else {
                in_ = *predecessor_out;
                reachable = true;
            }
        }

        bool returns{reachable};
        if (reachable) {
            out_ = in_;
            const std::uint32_t first{layout_.numbering.FirstNode(id, block_id)};
            for (std::size_t index{0}; returns && index < nodes.size(); ++index) {
                returns = ApplyNode(out_, nodes[index], first + static_cast<std::uint32_t>(index));
            }
        }

        llvm::Expected<bool> in_changed{Store(result.in[block_id], reachable, in_, procedure)};
        if (!in_changed) {
            return in_changed.takeError();
        }
        return Store(result.out[block_id], returns, out_, procedure);
    }

    [[nodiscard]] bool LiftUses(ProcedureResult& result, const Procedure& caller, const CallNode& call) {
        const bool report_at_call{program_.procedures[call.callee].is_implementation && !caller.is_implementation};
        bool changed{false};
        for (const auto& [key, prefix] : results_[call.callee].uses) {
            lifted_ = state_;
            ComposeInPlace(lifted_, prefix);
            SiteKey lifted_key{key};
            if (report_at_call) {
                lifted_key.reported_site = call.site;
            }
            changed = AddUse(result.uses, lifted_key, lifted_) || changed;
        }
        return changed;
    }

    [[nodiscard]] llvm::Expected<bool> CollectUsesAndSummary(const ProcedureId id) {
        const Procedure& procedure{program_.procedures[id]};
        ProcedureResult& result{results_[id]};
        bool changed{false};
        for (const BlockId block_id : layout_.orders[id].reverse_post_order) {
            const MaybeTransfer& block_in{result.in[block_id]};
            if (!block_in) {
                continue;
            }
            state_ = *block_in;
            const std::vector<Node>& nodes{procedure.blocks[block_id].nodes};
            const std::uint32_t first{layout_.numbering.FirstNode(id, block_id)};
            for (std::size_t index{0}; index < nodes.size(); ++index) {
                const Node& node{nodes[index]};
                if (const auto* const event{std::get_if<EventNode>(&node)}) {
                    if (!program_.events[event->event].guards.empty()) {
                        changed =
                            AddUse(result.uses, SiteKey{event->site, event->site, event->event}, state_) || changed;
                    }
                } else {
                    changed = LiftUses(result, procedure, std::get<CallNode>(node)) || changed;
                }
                if (!ApplyNode(state_, node, first + static_cast<std::uint32_t>(index))) {
                    break;
                }
            }
        }

        const MaybeTransfer& exit_out{result.out[procedure.exit]};
        if (exit_out != result.summary) {
            if (!IsBelow(result.summary, exit_out)) {
                return MakeError("the summary of '{0}' is not monotone", procedure.name);
            }
            result.summary = exit_out;
            changed = true;
        }
        return changed;
    }

    [[nodiscard]] llvm::Expected<bool> Analyze(const ProcedureId id) {
        const Procedure& procedure{program_.procedures[id]};
        const BlockOrder& order{layout_.orders[id]};
        ProcedureResult& result{results_[id]};
        if (result.in.size() != procedure.blocks.size()) {
            result.in.resize(procedure.blocks.size());
            result.out.resize(procedure.blocks.size());
        }

        llvm::BitVector dirty{static_cast<unsigned>(procedure.blocks.size())};
        for (const BlockId block : order.reverse_post_order) {
            dirty.set(block);
        }
        for (bool again{true}; again;) {
            again = false;
            for (const BlockId block : order.reverse_post_order) {
                if (!dirty.test(block)) {
                    continue;
                }
                dirty.reset(block);
                llvm::Expected<bool> out_changed{UpdateBlock(id, block)};
                if (!out_changed) {
                    return out_changed.takeError();
                }
                if (!*out_changed) {
                    continue;
                }
                for (const BlockId successor : order.successors[block]) {
                    dirty.set(successor);
                    again = again || order.position[successor] <= order.position[block];
                }
            }
        }
        return CollectUsesAndSummary(id);
    }
};

struct Violation {
    FactSet rejected;
    FactSet active;
    std::vector<AnchorId> origins;
    SiteKey key;
    AttributeId attribute{};
    Severity severity{};
    bool from_initial_state{};
};

[[nodiscard]] std::optional<Violation> Check(
    const Guard& guard, const FactSet& facts, const SiteKey& key, const FactSpace& space) {
    bool accepted{false};
    bool rejected{false};
    ForEachState(space, facts, guard.attribute, [&](const StateId state) {
        if (guard.accepted.test(space.Bit(guard.attribute, state))) {
            accepted = true;
        } else {
            rejected = true;
        }
    });
    if (!rejected) {
        return std::nullopt;
    }
    FactSet active{space.Restrict(facts, guard.attribute)};
    FactSet rejected_states{active};
    rejected_states.reset(guard.accepted);
    return Violation{
        std::move(rejected_states),
        std::move(active),
        {},
        key,
        guard.attribute,
        accepted ? Severity::kPossible : Severity::kDefinite,
        false};
}

struct OriginFact {
    AnchorId anchor{};
    StateId state{};
    bool initial{};
};

struct OriginAnalysis {
    FactSpace space;
    std::vector<OriginFact> facts;
    std::vector<std::optional<AttributeId>> origin_attribute;
    CoreSolution solution;
};

[[nodiscard]] bool Changes(const FactSpace& space, const TransferFunction& effect, const AttributeId attribute) {
    const std::uint32_t begin{space.Bit(attribute, 0)};
    const auto end{begin + static_cast<std::uint32_t>(space.state_count(attribute))};
    for (std::uint32_t bit{begin}; bit < end; ++bit) {
        if (effect.gen.test(bit) || !effect.keep.test(bit)) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] llvm::Expected<OriginAnalysis> ComputeOrigins(
    const Program& program,
    const FactSpace& space,
    const SolveOptions& options,
    const ProgramLayout& layout,
    const CallGraph& graph,
    const std::span<const AttributeId> attributes) {
    OriginAnalysis analysis;
    analysis.origin_attribute.assign(space.attribute_count(), std::nullopt);

    std::vector<std::uint32_t> first_setter_fact;
    first_setter_fact.reserve(attributes.size());
    for (const AttributeId attribute : attributes) {
        std::vector<std::string> names;
        ForEachState(space, options.initial, attribute, [&](const StateId state) {
            analysis.facts.push_back(OriginFact{0, state, true});
            names.emplace_back(space.state_name(attribute, state));
        });
        first_setter_fact.push_back(static_cast<std::uint32_t>(analysis.facts.size()));
        ForEachEventNode(program, layout.numbering, [&](std::uint32_t, const EventNode& event) {
            ForEachState(space, program.events[event.event].effect.gen, attribute, [&](const StateId state) {
                analysis.facts.push_back(OriginFact{event.site, state, false});
                names.push_back(program.anchors[event.site]);
            });
        });
        llvm::Expected<AttributeId> origin_attribute{
            analysis.space.AddAttribute(std::string{space.attribute_name(attribute)}, std::move(names))};
        if (!origin_attribute) {
            return origin_attribute.takeError();
        }
        analysis.origin_attribute[attribute] = *origin_attribute;
    }

    const TransferFunction identity{Identity(analysis.space)};
    std::vector<TransferFunction> node_effects;
    std::vector<std::uint32_t> slot(layout.numbering.count(), kNoSlot);
    std::vector<std::uint32_t> next_fact{first_setter_fact};
    ForEachEventNode(program, layout.numbering, [&](const std::uint32_t node, const EventNode& event) {
        const TransferFunction& effect{program.events[event.event].effect};
        for (std::size_t index{0}; index < attributes.size(); ++index) {
            const AttributeId attribute{attributes[index]};
            if (!Changes(space, effect, attribute)) {
                continue;
            }
            if (slot[node] == kNoSlot) {
                slot[node] = static_cast<std::uint32_t>(node_effects.size());
                node_effects.push_back(identity);
            }
            TransferFunction& own{node_effects[slot[node]]};
            const AttributeId origin_attribute{*analysis.origin_attribute[attribute]};
            const std::uint32_t begin{analysis.space.Bit(origin_attribute, 0)};
            const auto end{begin + static_cast<std::uint32_t>(analysis.space.state_count(origin_attribute))};
            for (std::uint32_t bit{begin}; bit < end; ++bit) {
                if (!effect.keep.test(space.Bit(attribute, analysis.facts[bit].state))) {
                    own.keep.reset(bit);
                }
            }
            ForEachState(space, effect.gen, attribute, [&](StateId) { own.gen.set(next_fact[index]++); });
        }
    });
    std::vector<const TransferFunction*> effects(layout.numbering.count(), &identity);
    for (std::size_t node{0}; node < slot.size(); ++node) {
        if (slot[node] != kNoSlot) {
            effects[node] = &node_effects[slot[node]];
        }
    }

    FactSet initial{analysis.space.Empty()};
    for (std::size_t index{0}; index < attributes.size(); ++index) {
        initial.set(analysis.space.Bit(*analysis.origin_attribute[attributes[index]], 0), first_setter_fact[index]);
    }
    CoreSolver solver{program, layout, effects, analysis.space};
    llvm::Expected<CoreSolution> solution{solver.Run(graph, options.root, initial)};
    if (!solution) {
        return solution.takeError();
    }
    analysis.solution = std::move(*solution);
    return analysis;
}

[[nodiscard]] const FactSet* OriginFactsAt(const CoreSolution& solution, const SiteKey& key) {
    if (key.event == kKernelExit) {
        return solution.exit_facts ? &*solution.exit_facts : nullptr;
    }
    const auto found{std::lower_bound(
        solution.sites.begin(), solution.sites.end(), key, [](const SiteState& site, const SiteKey& wanted) {
            return site.key < wanted;
        })};
    return found != solution.sites.end() && found->key == key ? &found->facts : nullptr;
}

void AttachOrigins(const OriginAnalysis& analysis, const FactSpace& space, Violation& violation) {
    const FactSet* const facts{OriginFactsAt(analysis.solution, violation.key)};
    if (facts == nullptr) {
        return;
    }
    const AttributeId origin_attribute{*analysis.origin_attribute[violation.attribute]};
    const std::uint32_t begin{analysis.space.Bit(origin_attribute, 0)};
    const auto end{begin + static_cast<std::uint32_t>(analysis.space.state_count(origin_attribute))};
    for (std::uint32_t bit{begin}; bit < end; ++bit) {
        if (!facts->test(bit)) {
            continue;
        }
        const OriginFact& fact{analysis.facts[bit]};
        if (!violation.rejected.test(space.Bit(violation.attribute, fact.state))) {
            continue;
        }
        if (fact.initial) {
            violation.from_initial_state = true;
        } else {
            violation.origins.push_back(fact.anchor);
        }
    }
    std::sort(violation.origins.begin(), violation.origins.end());
    violation.origins.erase(std::unique(violation.origins.begin(), violation.origins.end()), violation.origins.end());
}

[[nodiscard]] bool SameCause(const Finding& finding, const Violation& violation) {
    return finding.attribute == violation.attribute && finding.event == violation.key.event &&
           finding.severity == violation.severity && finding.from_initial_state == violation.from_initial_state &&
           finding.origins == violation.origins;
}

[[nodiscard]] llvm::Error VerifyOptions(const Program& program, const FactSpace& space, const SolveOptions& options) {
    if (options.root >= program.procedures.size()) {
        return MakeError("the root procedure is out of range");
    }
    if (options.initial.size() != space.size()) {
        return MakeError("the initial facts do not match the fact space");
    }
    for (std::size_t index{0}; index < space.attribute_count(); ++index) {
        const auto attribute{static_cast<AttributeId>(index)};
        if (!space.AnyState(options.initial, attribute)) {
            return MakeError("the initial facts have no state of '{0}'", space.attribute_name(attribute));
        }
    }
    if (!options.exit_guards.empty() && options.exit_site >= program.anchors.size()) {
        return MakeError("the exit site is out of range");
    }
    for (const Guard& guard : options.exit_guards) {
        if (llvm::Error error{VerifyGuard(guard, space)}) {
            return MakeError("exit guard: {0}", llvm::toString(std::move(error)));
        }
    }
    return llvm::Error::success();
}

}  // namespace

llvm::Expected<Solution> Solve(const Program& program, const FactSpace& space, const SolveOptions& options) {
    if (llvm::Error error{VerifyProgram(program, space)}) {
        return std::move(error);
    }
    if (llvm::Error error{VerifyOptions(program, space, options)}) {
        return std::move(error);
    }

    const ProgramLayout layout{BuildLayout(program)};
    const CallGraph graph{program, options.root};
    std::vector<const TransferFunction*> effects(layout.numbering.count(), nullptr);
    ForEachEventNode(program, layout.numbering, [&](const std::uint32_t node, const EventNode& event) {
        effects[node] = &program.events[event.event].effect;
    });
    CoreSolver solver{program, layout, effects, space};
    llvm::Expected<CoreSolution> core{solver.Run(graph, options.root, options.initial)};
    if (!core) {
        return core.takeError();
    }

    std::vector<Violation> violations;
    for (const SiteState& site : core->sites) {
        for (const Guard& guard : program.events[site.key.event].guards) {
            if (std::optional<Violation> violation{Check(guard, site.facts, site.key, space)}) {
                violations.push_back(std::move(*violation));
            }
        }
    }
    if (core->exit_facts) {
        const SiteKey exit{options.exit_site, options.exit_site, kKernelExit};
        for (const Guard& guard : options.exit_guards) {
            if (std::optional<Violation> violation{Check(guard, *core->exit_facts, exit, space)}) {
                violations.push_back(std::move(*violation));
            }
        }
    }

    if (!violations.empty()) {
        std::vector<AttributeId> attributes;
        attributes.reserve(violations.size());
        for (const Violation& violation : violations) {
            attributes.push_back(violation.attribute);
        }
        std::sort(attributes.begin(), attributes.end());
        attributes.erase(std::unique(attributes.begin(), attributes.end()), attributes.end());
        llvm::Expected<OriginAnalysis> origins{ComputeOrigins(program, space, options, layout, graph, attributes)};
        if (!origins) {
            return origins.takeError();
        }
        for (Violation& violation : violations) {
            AttachOrigins(*origins, space, violation);
        }
    }

    std::sort(violations.begin(), violations.end(), [](const Violation& left, const Violation& right) {
        return std::tie(
                   left.attribute, left.key.event, left.severity, left.origins, left.from_initial_state, left.key) <
               std::tie(
                   right.attribute,
                   right.key.event,
                   right.severity,
                   right.origins,
                   right.from_initial_state,
                   right.key);
    });
    Solution solution{std::move(core->sites), {}, std::move(core->exit_facts)};
    for (Violation& violation : violations) {
        if (!solution.findings.empty() && SameCause(solution.findings.back(), violation)) {
            Finding& finding{solution.findings.back()};
            finding.rejected_states |= violation.rejected;
            finding.active_states |= violation.active;
            finding.sites.push_back(violation.key);
            continue;
        }
        solution.findings.push_back(
            Finding{
                std::move(violation.rejected),
                std::move(violation.active),
                std::move(violation.origins),
                {violation.key},
                violation.key.event,
                violation.attribute,
                violation.severity,
                violation.from_initial_state});
    }
    return solution;
}

}  // namespace tt::lint
