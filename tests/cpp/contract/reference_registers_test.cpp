#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <vector>

#include "reference_registers.hpp"

namespace tt::lint::reference {
namespace {

using Registers = std::vector<unsigned>;

constexpr RegisterMachine::Operation kFirst{1};
constexpr RegisterMachine::Operation kSecond{2};
constexpr RegisterMachine::Operation kKernel{};

constexpr std::uint32_t Load(const unsigned target, const unsigned mode = 0) {
    return 0x70000000U | (target << 20U) | (mode << 16U);
}

constexpr std::uint32_t LoadImmediate(const unsigned target, const unsigned mode) {
    return 0x71000000U | (target << 20U) | (mode << 16U);
}

constexpr std::uint32_t Store(const unsigned source) { return 0x72000000U | (source << 20U); }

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
    return 0x93000000U | ((target & 3U) << 20U) | (target >> 2U);
}

constexpr std::uint32_t Replay(const unsigned length, const unsigned mode) {
    return 0x04000000U | (length << 4U) | mode;
}

class DataRegisters : public testing::Test {
    RegisterMachine machine_{true};

protected:
    [[nodiscard]] Registers Issue(const std::uint32_t word, const RegisterMachine::Operation operation) {
        std::vector<Obligation> violated;
        EXPECT_TRUE(machine_.Issue(word, operation, violated));
        Registers result;
        for (const auto& obligation : violated) {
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

TEST_F(DataRegisters, KeepTheirOwnerWhenHalfIsPreserved) {
    LoadAll(kSecond);
    for (const auto word : {Load(1, 14), Load(2, 15), LoadImmediate(3, 8), LoadImmediate(4, 10)}) {
        EXPECT_EQ(Issue(word, kFirst).size(), 1U);
    }
    for (const auto word : {Load(5, 4), LoadImmediate(6, 4)}) {
        EXPECT_EQ(Issue(word, kFirst), Registers{});
    }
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

TEST(RegisterMachine, IgnoresDataRegistersUnlessRequested) {
    RegisterMachine machine{false};
    std::vector<Obligation> violated;
    EXPECT_TRUE(machine.Issue(Store(3), kFirst, violated));
    EXPECT_TRUE(violated.empty());
}

}  // namespace
}  // namespace tt::lint::reference
