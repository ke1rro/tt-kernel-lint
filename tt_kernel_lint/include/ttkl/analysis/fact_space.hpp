#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "llvm/ADT/BitVector.h"
#include "llvm/Support/Error.h"

namespace tt::lint {

using AttributeId = std::uint16_t;
using StateId = std::uint16_t;
using FactSet = llvm::BitVector;

class FactSpace {
    struct Attribute {
        std::vector<std::string> state_names;
        std::string name;
        std::uint32_t offset{};
    };

    std::vector<Attribute> attributes_;
    std::uint32_t size_{};

public:
    [[nodiscard]] llvm::Expected<AttributeId> AddAttribute(std::string name, std::vector<std::string> state_names);

    [[nodiscard]] std::uint32_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t attribute_count() const noexcept { return attributes_.size(); }
    [[nodiscard]] std::size_t state_count(AttributeId attribute) const {
        return attributes_.at(attribute).state_names.size();
    }
    [[nodiscard]] std::string_view attribute_name(AttributeId attribute) const {
        return attributes_.at(attribute).name;
    }
    [[nodiscard]] std::string_view state_name(AttributeId attribute, StateId state) const {
        return attributes_.at(attribute).state_names.at(state);
    }
    [[nodiscard]] std::uint32_t Bit(AttributeId attribute, StateId state) const;
    [[nodiscard]] FactSet Empty() const { return FactSet{size_}; }
    [[nodiscard]] FactSet Full() const { return FactSet{size_, true}; }
    [[nodiscard]] FactSet Singleton(AttributeId attribute, StateId state) const;
    [[nodiscard]] FactSet Mask(AttributeId attribute) const;
    [[nodiscard]] FactSet Restrict(const FactSet& facts, AttributeId attribute) const;
    [[nodiscard]] bool AnyState(const FactSet& facts, AttributeId attribute) const;
    [[nodiscard]] std::vector<StateId> States(const FactSet& facts, AttributeId attribute) const;
};

}  // namespace tt::lint
