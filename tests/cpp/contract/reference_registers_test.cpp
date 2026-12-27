#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "llvm/ADT/STLExtras.h"

#include "reference_registers.hpp"

namespace tt::lint::reference {
namespace {

using Registers = std::vector<unsigned>;

constexpr RegisterMachine::Operation kFirst{1};
constexpr RegisterMachine::Operation kSecond{2};
constexpr RegisterMachine::Operation kKernel{};

constexpr std::uint32_t Load(const unsigned target) { return 0x7000c000U | (target << 20U); }

constexpr std::uint32_t LoadImmediate(const unsigned target, const unsigned mode) {
    return 0x71000000U | (target << 20U) | (mode << 16U);
}

constexpr std::uint32_t kAddressMode7{30};

constexpr std::uint32_t Store(const unsigned source) { return 0x7200c000U | (source << 20U); }

constexpr std::uint32_t Move(const unsigned source, const unsigned target, const unsigned mode = 0) {
    return 0x7c000000U | (source << 8U) | (target << 4U) | mode;
}

constexpr std::uint32_t MultiplyAdd(
    const unsigned first, const unsigned second, const unsigned third, const unsigned target) {
    return 0x84000000U | (first << 16U) | (second << 12U) | (third << 8U) | (target << 4U);
}

constexpr std::uint32_t Configure(const unsigned target, const unsigned mode) {
    return 0x91000000U | (target << 4U) | mode;
}

constexpr std::uint32_t RunSequence(const unsigned target) {
    return 0x9300c000U | ((target & 3U) << 20U) | (target >> 2U);
}

constexpr std::uint32_t Replay(const unsigned length, const unsigned mode) {
    return 0x04000000U | (length << 4U) | mode;
}

class DataRegisters : public testing::Test {
    LoadPlan plan_;
    RegisterMachine machine_{true, plan_};

protected:
    void SetUp() override { machine_.WriteThreadConfiguration(kAddressMode7, 0); }

    [[nodiscard]] Registers Issue(const std::uint32_t word, const RegisterMachine::Operation operation) {
        RegisterFindings found;
        EXPECT_TRUE(machine_.Issue(word, operation, found));
        Registers result;
        for (const auto& obligation : found.violated) {
            result.push_back(obligation.subject - kFirstDataRegister);
        }
        return result;
    }

    void LoadAll(const RegisterMachine::Operation operation) {
        for (unsigned target{0}; target < kDataRegisterCount; ++target) {
            EXPECT_EQ(Issue(Load(target), operation), Registers{});
        }
    }
};

TEST_F(DataRegisters, BelongToTheLastLoader) {
    EXPECT_EQ(Issue(Store(3), kFirst), Registers{3});
    LoadAll(kFirst);
    EXPECT_EQ(Issue(Store(3), kFirst), Registers{});
    EXPECT_EQ(Issue(Store(3), kSecond), Registers{3});
    EXPECT_EQ(Issue(LoadImmediate(3, 2), kSecond), Registers{});
    EXPECT_EQ(Issue(Store(3), kFirst), Registers{3});
    EXPECT_EQ(Issue(Load(3), kKernel), Registers{});
    EXPECT_EQ(Issue(Store(3), kSecond), Registers{3});
    EXPECT_EQ(Issue(Store(3), kKernel), Registers{});
}

TEST_F(DataRegisters, AreReadThroughEverySourceField) {
    LoadAll(kSecond);
    EXPECT_EQ(Issue(MultiplyAdd(1, 2, 3, 4), kFirst), (Registers{1, 2, 3}));
    EXPECT_EQ(Issue(MultiplyAdd(4, 9, 10, 5), kFirst), Registers{});
    EXPECT_EQ(Issue(Move(5, 6), kFirst), Registers{});
    EXPECT_EQ(Issue(Move(7, 6), kFirst), Registers{7});
    EXPECT_EQ(Issue(Store(6), kSecond), Registers{6});
}

TEST_F(DataRegisters, FeedTheConfiguration) {
    LoadAll(kSecond);
    EXPECT_EQ(Issue(Configure(12, 0), kFirst), Registers{0});
    EXPECT_EQ(Issue(Configure(12, 1), kFirst), Registers{});
    EXPECT_EQ(Issue(Configure(3, 1), kFirst), Registers{0});
}

TEST_F(DataRegisters, AreNotTouchedByWordsThatBecomeTemplates) {
    LoadAll(kSecond);
    EXPECT_EQ(Issue(MultiplyAdd(1, 2, 3, 12), kFirst), Registers{});
    EXPECT_EQ(Issue(Move(1, 13), kFirst), Registers{});
    EXPECT_EQ(Issue(Store(3), kSecond), Registers{});
}

TEST_F(DataRegisters, AreLoadedByARunningSequence) {
    LoadAll(kSecond);
    EXPECT_EQ(Issue(Configure(4, 1), kFirst), Registers{});
    EXPECT_EQ(Issue(RunSequence(6), kFirst), Registers{});
    EXPECT_EQ(Issue(Store(6), kFirst), Registers{});
    EXPECT_EQ(Issue(Store(2), kFirst), Registers{2});
}

TEST_F(DataRegisters, AreAccessedWhenARecordingRuns) {
    constexpr unsigned kOnlyRecord{1};
    LoadAll(kSecond);
    EXPECT_EQ(Issue(Replay(2, kOnlyRecord), kFirst), Registers{});
    EXPECT_EQ(Issue(Store(1), kFirst), Registers{});
    EXPECT_EQ(Issue(Load(2), kFirst), Registers{});
    EXPECT_EQ(Issue(Store(2), kSecond), Registers{});
    EXPECT_EQ(Issue(Replay(2, 0), kFirst), Registers{1});
    EXPECT_EQ(Issue(Store(2), kFirst), Registers{});
}

TEST(RegisterMachine, IssuesOnlyTheWordsThatAMaskedLoopEnables) {
    constexpr std::uint32_t kNop{0x02000000};
    constexpr std::array<std::uint32_t, 9> kWords{0, 0, 0, Store(3), 0, 0, 0, kNop, 0};
    constexpr unsigned kFlags{1};
    constexpr std::uint32_t kRunOnce{0x01000000};
    constexpr std::uint32_t kSkipOnce{0x01000001};
    const LoadPlan plan;
    RegisterMachine machine{true, plan};
    machine.WriteThreadConfiguration(kAddressMode7, 0);
    for (const auto& [index, word] : llvm::enumerate(kWords)) {
        EXPECT_TRUE(machine.StoreTemplate(static_cast<unsigned>(index), word, kFirst));
    }
    RegisterFindings found;
    EXPECT_TRUE(machine.Issue(kSkipOnce, kFirst, found));
    EXPECT_TRUE(found.violated.empty());
    EXPECT_TRUE(machine.Issue(kRunOnce, kFirst, found));
    EXPECT_EQ(found.violated.size(), 1U);
    for (const std::uint32_t flags : {1U, 2U, 3U}) {
        EXPECT_TRUE(machine.StoreTemplate(kFlags, flags, kFirst));
        EXPECT_FALSE(machine.Issue(kRunOnce, kFirst, found));
    }
}

TEST(RegisterMachine, IgnoresDataRegistersUnlessRequested) {
    const LoadPlan plan;
    RegisterMachine machine{false, plan};
    machine.WriteThreadConfiguration(kAddressMode7, 0);
    RegisterFindings found;
    EXPECT_TRUE(machine.Issue(Store(3), kFirst, found));
    EXPECT_TRUE(found.violated.empty());
}

class AddressModeContents : public testing::Test {
    static constexpr std::uint32_t kFirstWord{23};
    LoadPlan plan_;
    RegisterMachine machine_{false, plan_};

protected:
    enum class Outcome : std::uint8_t { kRight, kViolated, kUndecided, kUnjudged };

    void Plan(const RegisterMachine::Operation operation, const unsigned mode, const std::uint32_t content) {
        plan_.Add(operation, mode, content);
    }
    void PlanUnknownWord(const RegisterMachine::Operation operation) { plan_.AddUnknownWord(operation); }
    void PlanUnknownCall(const RegisterMachine::Operation operation) { plan_.AddUnknownCall(operation); }
    void Program(const unsigned mode, const std::uint32_t value) {
        machine_.WriteThreadConfiguration(kFirstWord + mode, value);
    }

    [[nodiscard]] Outcome Issue(const std::uint32_t word, const RegisterMachine::Operation operation) {
        RegisterFindings found;
        EXPECT_TRUE(machine_.Issue(word, operation, found));
        EXPECT_LE(found.violated.size() + found.undecided.size() + found.unjudged.size(), 1U);
        if (!found.violated.empty()) {
            return Outcome::kViolated;
        }
        if (!found.undecided.empty()) {
            return Outcome::kUndecided;
        }
        return found.unjudged.empty() ? Outcome::kRight : Outcome::kUnjudged;
    }

    [[nodiscard]] Outcome Use(const unsigned mode, const RegisterMachine::Operation operation) {
        constexpr std::uint32_t kStoreConstant{0x72900000};
        constexpr unsigned kFirstUpperMode{4};
        return Issue(kStoreConstant | ((mode - kFirstUpperMode) << 14U), operation);
    }
};

TEST_F(AddressModeContents, HoldWhatTheOperationLoadsItself) {
    Plan(kFirst, 6, 2);
    Plan(kSecond, 6, 3);
    EXPECT_EQ(Use(6, kFirst), Outcome::kViolated);
    Program(6, 2);
    EXPECT_EQ(Use(6, kFirst), Outcome::kRight);
    EXPECT_EQ(Use(6, kSecond), Outcome::kViolated);
    Program(6, 0x2002);
    EXPECT_EQ(Use(6, kFirst), Outcome::kRight);
    Program(6, 0x1002);
    EXPECT_EQ(Use(6, kFirst), Outcome::kViolated);
}

TEST_F(AddressModeContents, AreUndecidedForAnOperationThatLoadsNone) {
    EXPECT_EQ(Use(5, kFirst), Outcome::kViolated);
    EXPECT_EQ(Use(5, kKernel), Outcome::kViolated);
    Program(5, 0);
    EXPECT_EQ(Use(5, kFirst), Outcome::kUndecided);
    EXPECT_EQ(Use(5, kKernel), Outcome::kUndecided);
}

TEST_F(AddressModeContents, MayRest) {
    EXPECT_EQ(Use(7, kFirst), Outcome::kViolated);
    Program(7, 0);
    EXPECT_EQ(Use(7, kFirst), Outcome::kRight);
    Program(7, 1);
    EXPECT_EQ(Use(7, kFirst), Outcome::kViolated);
}

TEST_F(AddressModeContents, AreNotJudgedIfTheOperationIssuesUnknownWords) {
    PlanUnknownWord(kFirst);
    EXPECT_EQ(Use(4, kFirst), Outcome::kViolated);
    Program(4, 1);
    EXPECT_EQ(Use(4, kFirst), Outcome::kUnjudged);
}

TEST_F(AddressModeContents, AreUndecidedAfterAnUnknownCall) {
    Plan(kSecond, 7, 2);
    PlanUnknownCall(kFirst);
    Program(7, 1);
    EXPECT_EQ(Use(7, kFirst), Outcome::kUndecided);
    EXPECT_EQ(Use(7, kSecond), Outcome::kViolated);
    PlanUnknownCall(kKernel);
    EXPECT_EQ(Use(7, kSecond), Outcome::kUndecided);
}

TEST_F(AddressModeContents, AreUsedByEveryAccessToDst) {
    Plan(kFirst, 4, 1);
    Program(4, 2);
    EXPECT_EQ(Issue(0x70000000, kFirst), Outcome::kViolated);
    EXPECT_EQ(Issue(0x70c00000, kFirst), Outcome::kViolated);
    EXPECT_EQ(Issue(0x72c00000, kFirst), Outcome::kViolated);
    EXPECT_EQ(Issue(0x93000000, kKernel), Outcome::kUndecided);
    EXPECT_EQ(Issue(0x71000000, kFirst), Outcome::kRight);
}

TEST(ProgrammableConstants, AreNotJudgedIfTheyHoldTheOnlyNumberOfTheReader) {
    constexpr unsigned kUnsignedHalf{2};
    const auto is_left_open{[&](const std::uint32_t held, const std::vector<std::optional<std::uint32_t>>& loaded) {
        LoadPlan plan;
        for (const auto& content : loaded) {
            plan.AddConstant(kFirst, 12, content);
        }
        RegisterMachine machine{false, plan};
        machine.WriteThreadConfiguration(kAddressMode7, 0);
        RegisterFindings found;
        EXPECT_TRUE(machine.Issue(LoadImmediate(0, kUnsignedHalf) | held, kSecond, found));
        EXPECT_TRUE(machine.Issue(Configure(12, 0), kSecond, found));
        EXPECT_TRUE(machine.Issue(MultiplyAdd(12, 9, 9, 1), kFirst, found));
        return found.violated.empty() && !found.unjudged.empty();
    }};
    EXPECT_TRUE(is_left_open(7, {7}));
    EXPECT_FALSE(is_left_open(8, {7}));
    EXPECT_FALSE(is_left_open(7, {7, 8}));
    EXPECT_FALSE(is_left_open(7, {7, std::nullopt}));
    EXPECT_FALSE(is_left_open(7, {}));
}

TEST(ProgrammableConstants, ArePlannedFromTheWordsOfABlock) {
    constexpr unsigned kUnsignedHalf{2};
    const auto holds{[&](const std::vector<std::uint32_t>& words, const std::uint32_t content) {
        LoadPlan plan;
        ConstantLoads loads;
        for (const auto word : words) {
            loads.Issue(word, kFirst, plan);
        }
        return plan.MayLoadOnly(kFirst, 12, content);
    }};
    const auto load{LoadImmediate(0, kUnsignedHalf) | 7U};
    EXPECT_TRUE(holds({load, Configure(12, 0)}, 7));
    EXPECT_FALSE(holds({load, Configure(12, 0)}, 8));
    EXPECT_FALSE(holds({load, Configure(13, 0)}, 7));
    EXPECT_FALSE(holds({load, Load(0), Configure(12, 0)}, 7));
    EXPECT_FALSE(holds({load, Replay(1, 1), Configure(12, 0)}, 7));
    EXPECT_TRUE(holds({Configure(12, 1)}, 0x3b000000));
}

}  // namespace
}  // namespace tt::lint::reference
