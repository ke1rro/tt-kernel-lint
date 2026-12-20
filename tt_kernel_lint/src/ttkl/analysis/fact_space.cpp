#include "ttkl/analysis/fact_space.hpp"

#include <cassert>
#include <cstddef>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "llvm/Support/Error.h"

#include "error_util.hpp"

namespace tt::lint {

llvm::Expected<AttributeId> FactSpace::AddAttribute(std::string name, std::vector<std::string> state_names) {
    if (state_names.empty()) {
        return MakeError("attribute '{0}' has no states", name);
    }
    if (attributes_.size() >= std::numeric_limits<AttributeId>::max()) {
        return MakeError("too many attributes to add '{0}'", name);
    }
    if (state_names.size() > std::numeric_limits<StateId>::max() ||
        state_names.size() > std::numeric_limits<std::uint32_t>::max() - size_) {
        return MakeError("attribute '{0}' has too many states", name);
    }
    const auto attribute{static_cast<AttributeId>(attributes_.size())};
    const std::uint32_t offset{size_};
    size_ += static_cast<std::uint32_t>(state_names.size());
    attributes_.push_back(Attribute{std::move(state_names), std::move(name), offset});
    return attribute;
}

std::uint32_t FactSpace::Bit(const AttributeId attribute, const StateId state) const {
    const Attribute& owner{attributes_.at(attribute)};
    assert(state < owner.state_names.size() && "state out of range");
    return owner.offset + state;
}

FactSet FactSpace::Singleton(const AttributeId attribute, const StateId state) const {
    FactSet facts{Empty()};
    facts.set(Bit(attribute, state));
    return facts;
}

FactSet FactSpace::Mask(const AttributeId attribute) const {
    const Attribute& owner{attributes_.at(attribute)};
    FactSet facts{Empty()};
    facts.set(owner.offset, owner.offset + static_cast<std::uint32_t>(owner.state_names.size()));
    return facts;
}

FactSet FactSpace::Restrict(const FactSet& facts, const AttributeId attribute) const {
    FactSet restricted{Mask(attribute)};
    restricted &= facts;
    return restricted;
}

bool FactSpace::AnyState(const FactSet& facts, const AttributeId attribute) const {
    const Attribute& owner{attributes_.at(attribute)};
    const int found{owner.offset == 0 ? facts.find_first() : facts.find_next(owner.offset - 1)};
    return found >= 0 &&
           static_cast<std::uint32_t>(found) < owner.offset + static_cast<std::uint32_t>(owner.state_names.size());
}

std::vector<StateId> FactSpace::States(const FactSet& facts, const AttributeId attribute) const {
    const Attribute& owner{attributes_.at(attribute)};
    std::vector<StateId> states;
    for (std::size_t state{0}; state < owner.state_names.size(); ++state) {
        if (facts.test(owner.offset + static_cast<std::uint32_t>(state))) {
            states.push_back(static_cast<StateId>(state));
        }
    }
    return states;
}

}  // namespace tt::lint
