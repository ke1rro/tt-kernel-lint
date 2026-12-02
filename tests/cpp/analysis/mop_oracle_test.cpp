#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "llvm/Support/Error.h"

#include "ttkl/analysis/fact_space.hpp"
#include "ttkl/analysis/program.hpp"
#include "ttkl/analysis/solver.hpp"
#include "ttkl/analysis/transfer_function.hpp"

namespace tt::lint {
namespace {

constexpr std::uint32_t kPrograms{500};

struct RandomCase {
    Program program;
    FactSpace space;
    FactSet initial;
};

[[nodiscard]] std::size_t Uniform(std::mt19937& random, std::size_t low, std::size_t high) {
    return std::uniform_int_distribution<std::size_t>{low, high}(random);
}

[[nodiscard]] bool Chance(std::mt19937& random, double probability) {
    return std::bernoulli_distribution{probability}(random);
}

[[nodiscard]] FactSet RandomStates(const FactSpace& space, AttributeId attribute, std::mt19937& random) {
    const std::size_t count{space.state_count(attribute)};
    FactSet states{space.Empty()};
    for (std::size_t state{0}; state < count; ++state) {
        if (Chance(random, 0.5)) {
            states.set(space.Bit(attribute, static_cast<StateId>(state)));
        }
    }
    if (states.none()) {
        states.set(space.Bit(attribute, static_cast<StateId>(Uniform(random, 0, count - 1))));
    }
    return states;
}

[[nodiscard]] EventSemantics RandomEvent(const FactSpace& space, std::size_t index, std::mt19937& random) {
    EventSemantics event{Identity(space), "e" + std::to_string(index), {}};
    for (std::size_t attribute_index{0}; attribute_index < space.attribute_count(); ++attribute_index) {
        const auto attribute{static_cast<AttributeId>(attribute_index)};
        const auto state{static_cast<StateId>(Uniform(random, 0, space.state_count(attribute) - 1))};
        switch (Uniform(random, 0, 3)) {
            case 0: break;
            case 1: event.effect = Compose(event.effect, Reset(space, attribute, state)); break;
            case 2: event.effect = Compose(event.effect, WeakUpdate(space, attribute, state)); break;
            default:
                event.effect = Compose(event.effect, Filter(space, attribute, RandomStates(space, attribute, random)));
                break;
        }
        if (Chance(random, 0.5)) {
            event.guards.push_back(Guard{RandomStates(space, attribute, random), attribute});
        }
    }
    return event;
}

[[nodiscard]] RandomCase Generate(std::mt19937& random) {
    RandomCase test;
    const std::size_t attribute_count{Uniform(random, 2, 3)};
    for (std::size_t attribute{0}; attribute < attribute_count; ++attribute) {
        std::vector<std::string> states;
        for (std::size_t state{0}; state < Uniform(random, 2, 3); ++state) {
            states.push_back("s" + std::to_string(state));
        }
        llvm::cantFail(test.space.AddAttribute("a" + std::to_string(attribute), std::move(states)));
    }
    test.initial = test.space.Empty();
    for (std::size_t attribute{0}; attribute < attribute_count; ++attribute) {
        test.initial |= RandomStates(test.space, static_cast<AttributeId>(attribute), random);
    }

    const std::size_t event_count{Uniform(random, 4, 8)};
    for (std::size_t event{0}; event < event_count; ++event) {
        test.program.events.push_back(RandomEvent(test.space, event, random));
    }

    const std::size_t procedure_count{Uniform(random, 1, 3)};
    for (std::size_t index{0}; index < procedure_count; ++index) {
        Procedure procedure;
        procedure.name = "p" + std::to_string(index);
        procedure.blocks.resize(Uniform(random, 1, 6));
        procedure.exit = static_cast<BlockId>(procedure.blocks.size() - 1);
        for (std::size_t block{0}; block + 1 < procedure.blocks.size(); ++block) {
            for (std::size_t edge{0}; edge < Uniform(random, 1, 2); ++edge) {
                const std::size_t target{Uniform(random, 0, procedure.blocks.size() - 1)};
                procedure.blocks[target].predecessors.push_back(static_cast<BlockId>(block));
            }
        }
        for (std::size_t block{0}; block < procedure.blocks.size(); ++block) {
            for (std::size_t node{0}; node < Uniform(random, 0, 3); ++node) {
                const auto site{static_cast<AnchorId>(test.program.anchors.size())};
                test.program.anchors.push_back(
                    procedure.name + ":" + std::to_string(block) + ":" + std::to_string(node));
                if (index + 1 < procedure_count && Chance(random, 0.25)) {
                    const auto callee{static_cast<ProcedureId>(Uniform(random, index + 1, procedure_count - 1))};
                    procedure.blocks[block].nodes.emplace_back(CallNode{callee, site});
                } else {
                    const auto event{static_cast<EventId>(Uniform(random, 0, event_count - 1))};
                    procedure.blocks[block].nodes.emplace_back(EventNode{event, site});
                }
            }
        }
        test.program.procedures.push_back(std::move(procedure));
    }
    return test;
}

struct Frame {
    std::size_t node{};
    ProcedureId procedure{};
    BlockId block{};
};

struct OracleResult {
    std::map<SiteKey, FactSet> sites;
    std::optional<FactSet> exit_facts;
};

[[nodiscard]] std::vector<std::uint64_t> Encode(const std::vector<Frame>& stack, const FactSet& facts) {
    std::vector<std::uint64_t> key;
    for (const Frame& frame : stack) {
        key.push_back(frame.procedure);
        key.push_back(frame.block);
        key.push_back(frame.node);
    }
    key.push_back(UINT64_MAX);
    for (const unsigned bit : facts.set_bits()) {
        key.push_back(bit);
    }
    return key;
}

[[nodiscard]] OracleResult Explore(const RandomCase& test) {
    const Program& program{test.program};
    std::vector<std::vector<std::vector<BlockId>>> successors(program.procedures.size());
    for (std::size_t procedure{0}; procedure < program.procedures.size(); ++procedure) {
        const std::vector<Block>& blocks{program.procedures[procedure].blocks};
        successors[procedure].resize(blocks.size());
        for (std::size_t block{0}; block < blocks.size(); ++block) {
            for (const BlockId predecessor : blocks[block].predecessors) {
                successors[procedure][predecessor].push_back(static_cast<BlockId>(block));
            }
        }
    }

    OracleResult result;
    std::set<std::vector<std::uint64_t>> visited;
    std::deque<std::pair<std::vector<Frame>, FactSet>> queue;
    const auto push{[&visited, &queue](std::vector<Frame> stack, FactSet facts) {
        if (visited.insert(Encode(stack, facts)).second) {
            queue.emplace_back(std::move(stack), std::move(facts));
        }
    }};
    push({Frame{0, 0, program.procedures[0].entry}}, test.initial);

    while (!queue.empty()) {
        auto [stack, facts] = std::move(queue.front());
        queue.pop_front();
        Frame& top{stack.back()};
        const Procedure& procedure{program.procedures[top.procedure]};
        const Block& block{procedure.blocks[top.block]};
        if (top.node < block.nodes.size()) {
            const Node& node{block.nodes[top.node]};
            ++top.node;
            if (const auto* event{std::get_if<EventNode>(&node)}) {
                const EventSemantics& semantics{program.events[event->event]};
                if (!semantics.guards.empty()) {
                    const SiteKey key{event->site, event->site, event->event};
                    const auto existing{result.sites.find(key)};
                    if (existing == result.sites.end()) {
                        result.sites.emplace(key, facts);
                    } else {
                        existing->second |= facts;
                    }
                }
                push(std::move(stack), Apply(semantics.effect, facts));
            } else {
                const ProcedureId callee{std::get<CallNode>(node).callee};
                stack.push_back(Frame{0, callee, program.procedures[callee].entry});
                push(std::move(stack), std::move(facts));
            }
            continue;
        }
        if (top.block == procedure.exit) {
            stack.pop_back();
            if (stack.empty()) {
                if (result.exit_facts) {
                    *result.exit_facts |= facts;
                } else {
                    result.exit_facts = facts;
                }
                continue;
            }
            push(std::move(stack), std::move(facts));
            continue;
        }
        for (const BlockId successor : successors[top.procedure][top.block]) {
            std::vector<Frame> next{stack};
            next.back().block = successor;
            next.back().node = 0;
            push(std::move(next), facts);
        }
    }
    return result;
}

TEST(MopOracleTest, SolverEqualsTheUnionOverAllPaths) {
    std::size_t compared_sites{0};
    std::size_t joined_sites{0};
    std::size_t called_sites{0};
    for (std::uint32_t seed{1}; seed <= kPrograms; ++seed) {
        SCOPED_TRACE("seed " + std::to_string(seed));
        std::mt19937 random{seed};
        const RandomCase test{Generate(random)};

        llvm::Expected<Solution> solution{Solve(test.program, test.space, SolveOptions{test.initial, {}, 0, 0})};
        ASSERT_TRUE(static_cast<bool>(solution)) << llvm::toString(solution.takeError());
        const OracleResult expected{Explore(test)};

        std::map<SiteKey, FactSet> actual;
        for (const SiteState& site : solution->sites) {
            actual.emplace(site.key, site.facts);
        }
        ASSERT_EQ(actual.size(), expected.sites.size());
        for (const auto& [key, facts] : expected.sites) {
            const auto found{actual.find(key)};
            ASSERT_NE(found, actual.end()) << "missing site " << test.program.anchors[key.site];
            EXPECT_EQ(found->second, facts) << "site " << test.program.anchors[key.site];
            ++compared_sites;
            if (!test.program.anchors[key.site].starts_with("p0:")) {
                ++called_sites;
            }
            for (std::size_t attribute{0}; attribute < test.space.attribute_count(); ++attribute) {
                if (test.space.States(facts, static_cast<AttributeId>(attribute)).size() > 1) {
                    ++joined_sites;
                    break;
                }
            }
        }
        EXPECT_EQ(solution->exit_facts.has_value(), expected.exit_facts.has_value());
        if (solution->exit_facts && expected.exit_facts) {
            EXPECT_EQ(*solution->exit_facts, *expected.exit_facts);
        }
    }
    EXPECT_GT(compared_sites, std::size_t{1000});
    EXPECT_GT(joined_sites, compared_sites / 4);
    EXPECT_GT(called_sites, std::size_t{100});
    RecordProperty("compared_sites", static_cast<int>(compared_sites));
    RecordProperty("joined_sites", static_cast<int>(joined_sites));
    RecordProperty("called_sites", static_cast<int>(called_sites));
}

}  // namespace
}  // namespace tt::lint
