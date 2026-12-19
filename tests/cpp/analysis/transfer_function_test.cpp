#include "ttkl/analysis/transfer_function.hpp"

#include <cstddef>
#include <optional>
#include <random>
#include <vector>

#include <gtest/gtest.h>

#include "llvm/Support/Error.h"

#include "ttkl/analysis/fact_space.hpp"

namespace tt::lint {
namespace {

constexpr int kSamples{2000};

[[nodiscard]] FactSpace MakeSpace() {
    FactSpace space;
    llvm::cantFail(space.AddAttribute("a", {"a0", "a1"}));
    llvm::cantFail(space.AddAttribute("b", {"b0", "b1", "b2"}));
    llvm::cantFail(space.AddAttribute("c", {"c0", "c1", "c2", "c3"}));
    return space;
}

[[nodiscard]] FactSet RandomSet(const FactSpace& space, std::mt19937& random) {
    std::bernoulli_distribution coin{0.5};
    FactSet facts{space.Empty()};
    for (std::uint32_t bit{0}; bit < space.size(); ++bit) {
        if (coin(random)) {
            facts.set(bit);
        }
    }
    return facts;
}

[[nodiscard]] TransferFunction RandomFunction(const FactSpace& space, std::mt19937& random) {
    return TransferFunction{RandomSet(space, random), RandomSet(space, random)};
}

TEST(TransferFunctionTest, BasicFunctions) {
    const FactSpace space{MakeSpace()};
    FactSet facts{space.Singleton(0, 1)};
    facts |= space.Singleton(1, 0);
    facts |= space.Singleton(1, 2);

    EXPECT_EQ(Apply(Identity(space), facts), facts);

    const FactSet reset{Apply(Reset(space, 1, 1), facts)};
    EXPECT_EQ(space.States(reset, 0), (std::vector<StateId>{1}));
    EXPECT_EQ(space.States(reset, 1), (std::vector<StateId>{1}));

    const FactSet weak{Apply(WeakUpdate(space, 1, 1), facts)};
    EXPECT_EQ(space.States(weak, 1), (std::vector<StateId>{0, 1, 2}));

    FactSet accepted{space.Singleton(1, 2)};
    accepted |= space.Singleton(0, 0);
    const FactSet filtered{Apply(Filter(space, 1, accepted), facts)};
    EXPECT_EQ(space.States(filtered, 0), (std::vector<StateId>{1}));
    EXPECT_EQ(space.States(filtered, 1), (std::vector<StateId>{2}));
}

TEST(TransferFunctionTest, SelfCompositionPreservesGeneratedFacts) {
    const FactSpace space{MakeSpace()};
    for (const TransferFunction& effect :
         {Reset(space, 1, 2), WeakUpdate(space, 0, 1), Filter(space, 1, space.Singleton(1, 0))}) {
        const TransferFunction expected{Compose(effect, effect)};
        TransferFunction direct{effect};
        ComposeInPlace(direct, direct);
        EXPECT_EQ(direct, expected);

        MaybeTransfer wrapped{effect};
        ComposeInPlace(wrapped, wrapped);
        EXPECT_EQ(wrapped, expected);
    }
}

TEST(TransferFunctionTest, NoPathIsTheIdentityOfJoinAndAbsorbsComposition) {
    const FactSpace space{MakeSpace()};
    const MaybeTransfer function{Reset(space, 0, 1)};
    EXPECT_EQ(Join(function, std::nullopt), function);
    EXPECT_EQ(Join(std::nullopt, function), function);
    EXPECT_EQ(Compose(function, std::nullopt), std::nullopt);
    EXPECT_EQ(Compose(std::nullopt, function), std::nullopt);
}

TEST(TransferFunctionTest, AlgebraicLawsHold) {
    const FactSpace space{MakeSpace()};
    std::mt19937 random{20261201};
    for (int sample{0}; sample < kSamples; ++sample) {
        const TransferFunction f{RandomFunction(space, random)};
        const TransferFunction g{RandomFunction(space, random)};
        const TransferFunction h{RandomFunction(space, random)};
        const FactSet s{RandomSet(space, random)};
        const FactSet t{RandomSet(space, random)};

        EXPECT_EQ(Compose(Identity(space), f), f);
        EXPECT_EQ(Compose(f, Identity(space)), f);
        EXPECT_EQ(Compose(Compose(f, g), h), Compose(f, Compose(g, h)));
        EXPECT_EQ(Apply(Compose(f, g), s), Apply(g, Apply(f, s)));

        FactSet joined{Apply(f, s)};
        joined |= Apply(g, s);
        EXPECT_EQ(Apply(Join(f, g), s), joined);

        FactSet union_of_inputs{s};
        union_of_inputs |= t;
        FactSet union_of_outputs{Apply(f, s)};
        union_of_outputs |= Apply(f, t);
        EXPECT_EQ(Apply(f, union_of_inputs), union_of_outputs);

        TransferFunction composed_in_place{f};
        ComposeInPlace(composed_in_place, g);
        EXPECT_EQ(composed_in_place, Compose(f, g));
        TransferFunction joined_in_place{f};
        JoinInPlace(joined_in_place, g);
        EXPECT_EQ(joined_in_place, Join(f, g));

        EXPECT_TRUE(IsBelow(f, Join(f, g)));
        EXPECT_TRUE(IsBelow(g, Join(f, g)));
        EXPECT_TRUE(IsBelow(f, f));
    }
}

TEST(TransferFunctionTest, InPlaceOperationsHandleNoPath) {
    const FactSpace space{MakeSpace()};
    const TransferFunction reset{Reset(space, 1, 2)};

    MaybeTransfer function{std::nullopt};
    ComposeInPlace(function, reset);
    EXPECT_EQ(function, std::nullopt);
    JoinInPlace(function, MaybeTransfer{reset});
    EXPECT_EQ(function, MaybeTransfer{reset});
    ComposeInPlace(function, MaybeTransfer{std::nullopt});
    EXPECT_EQ(function, std::nullopt);

    EXPECT_TRUE(IsBelow(MaybeTransfer{std::nullopt}, MaybeTransfer{reset}));
    EXPECT_FALSE(IsBelow(MaybeTransfer{reset}, MaybeTransfer{std::nullopt}));
}

}  // namespace
}  // namespace tt::lint
