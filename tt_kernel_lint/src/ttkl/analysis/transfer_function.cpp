#include "ttkl/analysis/transfer_function.hpp"

#include <cstdint>
#include <optional>

#include "ttkl/analysis/fact_space.hpp"

namespace tt::lint {
namespace {

[[nodiscard]] std::uint32_t EndBit(const FactSpace& space, const AttributeId attribute) {
    return space.Bit(attribute, 0) + static_cast<std::uint32_t>(space.state_count(attribute));
}

}  // namespace

TransferFunction Identity(const FactSpace& space) { return TransferFunction{space.Empty(), space.Full()}; }

TransferFunction Reset(const FactSpace& space, const AttributeId attribute, const StateId state) {
    TransferFunction function{space.Singleton(attribute, state), space.Full()};
    function.keep.reset(space.Bit(attribute, 0), EndBit(space, attribute));
    return function;
}

TransferFunction WeakUpdate(const FactSpace& space, const AttributeId attribute, const StateId state) {
    return TransferFunction{space.Singleton(attribute, state), space.Full()};
}

TransferFunction Filter(const FactSpace& space, const AttributeId attribute, const FactSet& accepted) {
    TransferFunction function{space.Empty(), space.Full()};
    const std::uint32_t end{EndBit(space, attribute)};
    for (std::uint32_t bit{space.Bit(attribute, 0)}; bit < end; ++bit) {
        if (!accepted.test(bit)) {
            function.keep.reset(bit);
        }
    }
    return function;
}

void ComposeInPlace(TransferFunction& function, const TransferFunction& next) {
    if (&function == &next) {
        return;
    }
    function.gen &= next.keep;
    function.gen |= next.gen;
    function.keep &= next.keep;
}

void ComposeInPlace(MaybeTransfer& function, const TransferFunction& next) {
    if (function) {
        ComposeInPlace(*function, next);
    }
}

void ComposeInPlace(MaybeTransfer& function, const MaybeTransfer& next) {
    if (!next) {
        function.reset();
        return;
    }
    ComposeInPlace(function, *next);
}

void JoinInPlace(TransferFunction& function, const TransferFunction& other) {
    function.gen |= other.gen;
    function.keep |= other.keep;
}

void JoinInPlace(MaybeTransfer& function, const MaybeTransfer& other) {
    if (!other) {
        return;
    }
    if (!function) {
        function = *other;
        return;
    }
    JoinInPlace(*function, *other);
}

bool IsBelow(const TransferFunction& lower, const TransferFunction& upper) {
    return !lower.gen.test(upper.gen) && !lower.keep.test(upper.keep);
}

bool IsBelow(const MaybeTransfer& lower, const MaybeTransfer& upper) {
    if (!lower) {
        return true;
    }
    return upper && IsBelow(*lower, *upper);
}

TransferFunction Compose(const TransferFunction& first, const TransferFunction& second) {
    TransferFunction result{first};
    ComposeInPlace(result, second);
    return result;
}

MaybeTransfer Compose(const MaybeTransfer& first, const MaybeTransfer& second) {
    if (!first || !second) {
        return std::nullopt;
    }
    return Compose(*first, *second);
}

TransferFunction Join(const TransferFunction& left, const TransferFunction& right) {
    TransferFunction result{left};
    JoinInPlace(result, right);
    return result;
}

MaybeTransfer Join(const MaybeTransfer& left, const MaybeTransfer& right) {
    MaybeTransfer result{left};
    JoinInPlace(result, right);
    return result;
}

FactSet Apply(const TransferFunction& function, const FactSet& facts) {
    FactSet result{facts};
    result &= function.keep;
    result |= function.gen;
    return result;
}

}  // namespace tt::lint
