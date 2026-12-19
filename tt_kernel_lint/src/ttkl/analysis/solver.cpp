#include "ttkl/analysis/solver.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/GraphTraits.h"
#include "llvm/ADT/SCCIterator.h"
#include "llvm/ADT/SmallBitVector.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Error.h"

#include "ttkl/analysis/fact_space.hpp"
#include "ttkl/analysis/program.hpp"
#include "ttkl/analysis/transfer_function.hpp"

#include "error_util.hpp"

namespace tt::lint {
namespace {

constexpr std::uint32_t kUnreachable{std::numeric_limits<std::uint32_t>::max()};

struct BlockOrder {
    std::vector<llvm::SmallVector<BlockId, 2>> successors;
    std::vector<BlockId> reverse_post_order;
    std::vector<std::uint32_t> position;
};

[[nodiscard]] BlockOrder OrderBlocks(const Procedure& procedure);

struct CallGraphNode {
    std::vector<const CallGraphNode*> callees;
    BlockOrder order;
    ProcedureId procedure{};
};

class CallGraph {
    std::vector<CallGraphNode> nodes_;
    const CallGraphNode* root_{nullptr};

public:
    CallGraph(const Program& program, const ProcedureId root) :
        nodes_(program.procedures.size()), root_{&nodes_.at(root)} {
        std::vector<ProcedureId> pending{root};
        llvm::BitVector seen{static_cast<unsigned>(nodes_.size())};
        seen.set(root);
        while (!pending.empty()) {
            const ProcedureId caller{pending.back()};
            pending.pop_back();
            CallGraphNode& node{nodes_[caller]};
            node.procedure = caller;
            const Procedure& procedure{program.procedures[caller]};
            node.order = OrderBlocks(procedure);
            for (const BlockId block : node.order.reverse_post_order) {
                for (const Node& statement : procedure.blocks[block].nodes) {
                    if (const auto* const call{std::get_if<CallNode>(&statement)}) {
                        node.callees.push_back(&nodes_[call->callee]);
                        if (!seen.test(call->callee)) {
                            seen.set(call->callee);
                            pending.push_back(call->callee);
                        }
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

[[nodiscard]] BlockOrder OrderBlocks(const Procedure& procedure) {
    const std::size_t block_count{procedure.blocks.size()};
    BlockOrder order;
    order.successors.resize(block_count);
    for (std::size_t block{0}; block < block_count; ++block) {
        for (const BlockId predecessor : procedure.blocks[block].predecessors) {
            order.successors[predecessor].push_back(static_cast<BlockId>(block));
        }
    }

    llvm::SmallBitVector visited{static_cast<unsigned>(block_count)};
    llvm::SmallVector<std::pair<BlockId, std::size_t>, 8> stack{{procedure.entry, 0}};
    visited[procedure.entry] = true;
    while (!stack.empty()) {
        auto& [block, next_successor] = stack.back();
        const auto& successors{order.successors[block]};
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

struct OriginState {
    llvm::SmallSet<AnchorId, 2> setters;
    std::uint32_t bit{};
    bool keep{true};

    [[nodiscard]] bool operator==(const OriginState&) const = default;
};

using OriginTransfer = llvm::SmallVector<OriginState, 1>;

void ApplyEvent(TransferFunction& state, const TransferFunction& effect, AnchorId) { ComposeInPlace(state, effect); }

void ApplyEvent(OriginTransfer& state, const TransferFunction& effect, const AnchorId site) {
    for (OriginState& origin : state) {
        if (!effect.keep.test(origin.bit)) {
            origin.setters.clear();
            origin.keep = false;
        }
        if (effect.gen.test(origin.bit)) {
            origin.setters.insert(site);
        }
    }
}

void ComposeInPlace(OriginTransfer& state, const OriginTransfer& next) {
    for (std::size_t i{0}; i < state.size(); ++i) {
        if (!next[i].keep) {
            state[i] = next[i];
        } else {
            state[i].setters.insert(next[i].setters.begin(), next[i].setters.end());
        }
    }
}

void JoinInPlace(OriginTransfer& state, const OriginTransfer& other) {
    for (std::size_t i{0}; i < state.size(); ++i) {
        state[i].keep = state[i].keep || other[i].keep;
        state[i].setters.insert(other[i].setters.begin(), other[i].setters.end());
    }
}

[[nodiscard]] bool IsBelow(const OriginTransfer& lower, const OriginTransfer& upper) {
    for (std::size_t i{0}; i < lower.size(); ++i) {
        if (lower[i].keep && !upper[i].keep) {
            return false;
        }
        for (const AnchorId site : lower[i].setters) {
            if (!upper[i].setters.contains(site)) {
                return false;
            }
        }
    }
    return true;
}

template <typename Transfer>
[[nodiscard]] bool AddUse(std::map<SiteKey, Transfer>& uses, const SiteKey& key, const Transfer& prefix) {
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

template <typename Transfer>
struct ProcedureResult {
    std::map<SiteKey, Transfer> uses;
    std::optional<Transfer> summary;
    std::vector<std::optional<Transfer>> in;
    std::vector<std::optional<Transfer>> out;
};

template <typename Transfer>
class CoreSolver {
    using Result = ProcedureResult<Transfer>;
    using OptionalTransfer = std::optional<Transfer>;

    Transfer identity_;
    Transfer in_;
    Transfer out_;
    Transfer state_;
    Transfer lifted_;
    llvm::BitVector dirty_;
    std::vector<Result> results_;
    const Program& program_;

public:
    CoreSolver(const Program& program, Transfer identity) :
        identity_{std::move(identity)}, results_(program.procedures.size()), program_{program} {}
    CoreSolver(const CoreSolver&) = delete;
    CoreSolver(CoreSolver&&) = delete;
    CoreSolver& operator=(const CoreSolver&) = delete;
    CoreSolver& operator=(CoreSolver&&) = delete;
    ~CoreSolver() = default;

    [[nodiscard]] llvm::Expected<Result> Run(const CallGraph& graph) {
        for (auto component{llvm::scc_begin(&graph)}; !component.isAtEnd(); ++component) {
            const bool recursive{component.hasCycle()};
            for (bool changed{true}; changed;) {
                changed = false;
                for (const CallGraphNode* const node : *component) {
                    llvm::Expected<bool> node_changed{Analyze(*node)};
                    if (!node_changed) {
                        return node_changed.takeError();
                    }
                    changed = *node_changed || changed;
                }
                changed = changed && recursive;
            }
        }

        return std::move(results_[graph.root()->procedure]);
    }

private:
    [[nodiscard]] bool ApplyNode(Transfer& state, const Node& node) const {
        if (const auto* const event{std::get_if<EventNode>(&node)}) {
            ApplyEvent(state, program_.events[event->event].effect, event->site);
            return true;
        }
        const OptionalTransfer& summary{results_[std::get<CallNode>(node).callee].summary};
        if (!summary) {
            return false;
        }
        ComposeInPlace(state, *summary);
        return true;
    }

    [[nodiscard]] static llvm::Expected<bool> Store(
        OptionalTransfer& stored, const bool reachable, Transfer& value, const Procedure& procedure) {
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
        Result& result{results_[id]};

        bool reachable{false};
        if (block_id == procedure.entry) {
            in_ = identity_;
            reachable = true;
        }
        for (const BlockId predecessor : procedure.blocks[block_id].predecessors) {
            const OptionalTransfer& predecessor_out{result.out[predecessor]};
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
            for (const Node& node : nodes) {
                if (!ApplyNode(out_, node)) {
                    returns = false;
                    break;
                }
            }
        }

        llvm::Expected<bool> in_changed{Store(result.in[block_id], reachable, in_, procedure)};
        if (!in_changed) {
            return in_changed.takeError();
        }
        return Store(result.out[block_id], returns, out_, procedure);
    }

    [[nodiscard]] bool LiftUses(Result& result, const Procedure& caller, const CallNode& call) {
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

    [[nodiscard]] llvm::Expected<bool> CollectUsesAndSummary(const ProcedureId id, const BlockOrder& order) {
        const Procedure& procedure{program_.procedures[id]};
        Result& result{results_[id]};
        bool changed{false};
        for (const BlockId block_id : order.reverse_post_order) {
            const OptionalTransfer& block_in{result.in[block_id]};
            if (!block_in) {
                continue;
            }
            state_ = *block_in;
            const std::vector<Node>& nodes{procedure.blocks[block_id].nodes};
            for (const Node& node : nodes) {
                if (const auto* const event{std::get_if<EventNode>(&node)}) {
                    if (!program_.events[event->event].guards.empty()) {
                        changed =
                            AddUse(result.uses, SiteKey{event->site, event->site, event->event}, state_) || changed;
                    }
                } else {
                    changed = LiftUses(result, procedure, std::get<CallNode>(node)) || changed;
                }
                if (!ApplyNode(state_, node)) {
                    break;
                }
            }
        }

        const OptionalTransfer& exit_out{result.out[procedure.exit]};
        if (exit_out != result.summary) {
            if (result.summary && (!exit_out || !IsBelow(*result.summary, *exit_out))) {
                return MakeError("the summary of '{0}' is not monotone", procedure.name);
            }
            result.summary = exit_out;
            changed = true;
        }
        return changed;
    }

    [[nodiscard]] llvm::Expected<bool> Analyze(const CallGraphNode& node) {
        const ProcedureId id{node.procedure};
        const Procedure& procedure{program_.procedures[id]};
        const BlockOrder& order{node.order};
        Result& result{results_[id]};
        if (result.in.size() != procedure.blocks.size()) {
            result.in.resize(procedure.blocks.size());
            result.out.resize(procedure.blocks.size());
        }

        dirty_.resize(static_cast<unsigned>(procedure.blocks.size()));
        dirty_.set();
        for (bool again{true}; again;) {
            again = false;
            for (const BlockId block : order.reverse_post_order) {
                if (!dirty_.test(block)) {
                    continue;
                }
                dirty_.reset(block);
                llvm::Expected<bool> out_changed{UpdateBlock(id, block)};
                if (!out_changed) {
                    return out_changed.takeError();
                }
                if (!*out_changed) {
                    continue;
                }
                for (const BlockId successor : order.successors[block]) {
                    dirty_.set(successor);
                    again = again || order.position[successor] <= order.position[block];
                }
            }
        }
        return CollectUsesAndSummary(id, order);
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

[[nodiscard]] const OriginTransfer* FindOrigins(const ProcedureResult<OriginTransfer>& result, const SiteKey& key) {
    if (key.event == kKernelExit) {
        return result.summary ? &*result.summary : nullptr;
    }
    const auto found{result.uses.find(key)};
    return found == result.uses.end() ? nullptr : &found->second;
}

[[nodiscard]] llvm::Error AttachOrigins(
    const Program& program, const CallGraph& graph, const FactSet& initial, std::vector<Violation>& violations) {
    FactSet rejected{initial.size()};
    for (const Violation& violation : violations) {
        rejected |= violation.rejected;
    }

    OriginTransfer identity;
    identity.reserve(rejected.count());
    for (const unsigned bit : rejected.set_bits()) {
        identity.push_back(OriginState{{}, bit, true});
    }
    auto result{CoreSolver{program, std::move(identity)}.Run(graph)};
    if (!result) {
        return result.takeError();
    }
    for (Violation& violation : violations) {
        const OriginTransfer* const prefix{FindOrigins(*result, violation.key)};
        if (prefix == nullptr) {
            return MakeError(
                "origin analysis did not reach site {0} for event {1}", violation.key.site, violation.key.event);
        }
        for (const OriginState& origin : *prefix) {
            if (!violation.rejected.test(origin.bit)) {
                continue;
            }
            if (origin.keep && initial.test(origin.bit)) {
                violation.from_initial_state = true;
            }
            violation.origins.insert(violation.origins.end(), origin.setters.begin(), origin.setters.end());
        }
        std::sort(violation.origins.begin(), violation.origins.end());
        violation.origins.erase(
            std::unique(violation.origins.begin(), violation.origins.end()), violation.origins.end());
    }
    return llvm::Error::success();
}

[[nodiscard]] llvm::Expected<Solution> SolveFacts(
    const Program& program, const FactSpace& space, const CallGraph& graph, const FactSet& initial) {
    auto result{CoreSolver{program, Identity(space)}.Run(graph)};
    if (!result) {
        return result.takeError();
    }
    Solution solution;
    solution.sites.reserve(result->uses.size());
    for (const auto& [key, prefix] : result->uses) {
        solution.sites.push_back(SiteState{Apply(prefix, initial), key});
    }
    if (result->summary) {
        solution.exit_facts = Apply(*result->summary, initial);
    }
    return solution;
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

    const CallGraph graph{program, options.root};
    llvm::Expected<Solution> core{SolveFacts(program, space, graph, options.initial)};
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
        if (llvm::Error error{AttachOrigins(program, graph, options.initial, violations)}) {
            return std::move(error);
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
    Solution& solution{*core};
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
    return core;
}

}  // namespace tt::lint
