#pragma once

#include <optional>

#include "ttkl/analysis/fact_space.hpp"

namespace tt::lint {

struct TransferFunction {
    FactSet gen;
    FactSet keep;

    [[nodiscard]] bool operator==(const TransferFunction&) const = default;
};

/** std::nullopt means that no path reaches the point. */
using MaybeTransfer = std::optional<TransferFunction>;

[[nodiscard]] TransferFunction Identity(const FactSpace& space);
[[nodiscard]] TransferFunction Reset(const FactSpace& space, AttributeId attribute, StateId state);
[[nodiscard]] TransferFunction WeakUpdate(const FactSpace& space, AttributeId attribute, StateId state);
[[nodiscard]] TransferFunction Filter(const FactSpace& space, AttributeId attribute, const FactSet& accepted);

/** `second` after `first`. */
[[nodiscard]] TransferFunction Compose(const TransferFunction& first, const TransferFunction& second);
[[nodiscard]] MaybeTransfer Compose(const MaybeTransfer& first, const MaybeTransfer& second);
[[nodiscard]] TransferFunction Join(const TransferFunction& left, const TransferFunction& right);
[[nodiscard]] MaybeTransfer Join(const MaybeTransfer& left, const MaybeTransfer& right);
[[nodiscard]] FactSet Apply(const TransferFunction& function, const FactSet& facts);

void ComposeInPlace(TransferFunction& function, const TransferFunction& next);
void ComposeInPlace(MaybeTransfer& function, const TransferFunction& next);
void ComposeInPlace(MaybeTransfer& function, const MaybeTransfer& next);
void JoinInPlace(TransferFunction& function, const TransferFunction& other);
void JoinInPlace(MaybeTransfer& function, const MaybeTransfer& other);

[[nodiscard]] bool IsBelow(const TransferFunction& lower, const TransferFunction& upper);
[[nodiscard]] bool IsBelow(const MaybeTransfer& lower, const MaybeTransfer& upper);

}  // namespace tt::lint
