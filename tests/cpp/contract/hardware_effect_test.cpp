#include "ttkl/contract/hardware_effect.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/raw_ostream.h"

#include "tt_metal_instructions.hpp"

namespace tt::lint::contract {
namespace {

using Effects = llvm::SmallVector<HardwareEffect, 8>;

constexpr std::uint32_t kAllBits{0xffffffffU};
constexpr unsigned kWordBits{32};
constexpr std::size_t kOpcodeCount{256};
constexpr std::array kArchitectures{Architecture::kWormhole, Architecture::kBlackhole};
constexpr std::string_view kAnywhere{"write anywhere[*]&ffffffff=?"};

std::span<const fixture::EncodedMacro> WordsOf(const Architecture architecture) {
    return architecture == Architecture::kWormhole ? std::span<const fixture::EncodedMacro>{fixture::kWormholeWords}
                                                   : std::span<const fixture::EncodedMacro>{fixture::kBlackholeWords};
}

std::uint32_t Encode(const std::string_view macro, const Architecture architecture) {
    const auto words{WordsOf(architecture)};
    const auto found{std::ranges::find(words, macro, &fixture::EncodedMacro::macro)};
    if (found == words.end()) {
        ADD_FAILURE() << "no encoded word for " << macro;
        return 0;
    }
    return found->word;
}

llvm::StringRef SpaceName(const StateSpace space) {
    switch (space) {
        case StateSpace::kConfig: return "config";
        case StateSpace::kThreadConfig: return "thread";
        case StateSpace::kMacroOperation: return "macro";
        case StateSpace::kReplay: return "replay";
        case StateSpace::kSfpuConfig: return "sfpu";
        case StateSpace::kSfpuData: return "data";
        case StateSpace::kAddressMode: return "mode";
        case StateSpace::kUnresolved: return "anywhere";
    }
    return "invalid";
}

std::string Describe(const HardwareEffect& effect) {
    const bool is_write{effect.access == AccessKind::kWrite};
    std::string text;
    llvm::raw_string_ostream stream{text};
    stream << (is_write ? "write " : "read ") << SpaceName(effect.space) << '['
           << (effect.address ? llvm::utostr(*effect.address) : "*") << ']';
    if (is_write) {
        stream << '&' << llvm::format_hex_no_prefix(effect.mask, 8);
    }
    if (is_write || effect.value) {
        stream << '=' << (effect.value ? llvm::utohexstr(*effect.value, true) : "?");
    }
    return text;
}

std::string Describe(const Effects& effects) {
    return llvm::join(llvm::map_range(effects, [](const HardwareEffect& effect) { return Describe(effect); }), "; ");
}

std::string Decode(const std::string_view macro, const Architecture architecture, const std::uint32_t unknown = 0) {
    Effects effects;
    const InstructionWord word{.known = ~unknown, .bits = Encode(macro, architecture) & ~unknown};
    EXPECT_TRUE(AppendInstructionEffects(word, architecture, effects)) << macro;
    llvm::erase_if(effects, [](const HardwareEffect& effect) { return effect.space == StateSpace::kSfpuData; });
    return Describe(effects);
}

std::string DataRegistersOf(const std::string_view macro, const Architecture architecture) {
    Effects effects;
    EXPECT_TRUE(
        AppendInstructionEffects({.known = kAllBits, .bits = Encode(macro, architecture)}, architecture, effects))
        << macro;
    std::string reads{"read"};
    std::string writes{"write"};
    for (const auto& effect : effects) {
        if (effect.space == StateSpace::kSfpuData) {
            (effect.access == AccessKind::kRead ? reads : writes) +=
                effect.address ? ' ' + llvm::utostr(*effect.address) : " any";
        }
    }
    return reads + ", " + writes;
}

bool Covers(const HardwareEffect& wide, const HardwareEffect& exact) {
    if (wide.space == StateSpace::kUnresolved) {
        return wide.access == AccessKind::kWrite;
    }
    const bool covers_mask{exact.access == AccessKind::kRead || (exact.mask & ~wide.mask) == 0};
    return wide.space == exact.space && wide.access == exact.access && covers_mask &&
           (!wide.address || wide.address == exact.address) && (!wide.value || wide.value == exact.value);
}

struct MacroCase {
    std::string_view macro;
    std::string_view effects;
};

constexpr auto kSharedCases = std::to_array<MacroCase>({
    {"TT_OP_SETC16(2, 5)", "write thread[2]&0000ffff=5"},
    {"TT_OP_SETC16(0, 1)", "write thread[0]&0000ffff=1; write config[*]&ffffffff=?"},
    {"TT_OP_SETC16(128, 1)", "write thread[*]&0000ffff=1; write config[*]&ffffffff=?; write mode[*]&00001fff=1"},
    {"TT_OP_WRCFG(4, 0, 70)", "write config[70]&ffffffff=?"},
    {"TT_OP_WRCFG(4, 1, 70)",
     "write config[68]&ffffffff=?; write config[69]&ffffffff=?; "
     "write config[70]&ffffffff=?; write config[71]&ffffffff=?"},
    {"TT_OP_WRCFG(4, 0, 4)", "write config[4]&ffffffff=?; write config[*]&ffffffff=?"},
    {"TT_OP_RMWCIB1(0x0f, 0x35, 9)", "write config[9]&00000f00=500"},
    {"TT_OP_RMWCIB3(0xff, 0x80, 9)", "write config[9]&ff000000=80000000"},
    {"TT_OP_RMWCIB0(0, 0xff, 9)", ""},
    {"TT_OP_REG2FLOP(1, 2, 0, 0, 20, 3)", ""},
    {"TT_OP_REG2FLOP(1, 1, 0, 0, 20, 3)", kAnywhere},
    {"TT_OP_XMOV(0, 1)", "write config[*]&ffffffff=?"},
    {"TT_OP_MOP_CFG(0x1234)", "write macro[9]&0000ffff=1234"},
    {"TT_OP_MOP(1, 0, 0)", "read macro[*]=1"},
    {"TT_OP_REPLAY(16, 4, 0, 1)", "write replay[16]&ffffffff=4"},
    {"TT_OP_REPLAY(16, 4, 0, 0)", "read replay[16]=4"},
    {"TT_OP_REPLAY(20, 16, 0, 0)", "read replay[*]"},
    {"TT_OP_REPLAY(0, 0, 0, 0)", "read replay[0]=20"},
    {"TT_OP_STOREREG(4, 0x10000)", ""},
    {"TT_OP_STOREREG(4, 0x4400)", kAnywhere},
    {"TT_OP_STOREIND(1, 0, 0, 0, 0, 1, 2)", ""},
    {"TT_OP_STOREIND(0, 1, 0, 0, 0, 1, 2)", kAnywhere},
    {"TT_OP_STOREIND(0, 0, 1, 0, 0, 1, 2)", ""},
    {"TT_OP_SETPKEDGOF(1, 2, 3, 4)", kAnywhere},
    {"TT_OP_STALLWAIT(1, 2)", ""},
    {"TT_OP_SETDMAREG(0, 5, 0, 6)", ""},
    {"TT_OP_SFPCONFIG(0, 3, 0)", "write sfpu[3]&ffffffff=?"},
    {"TT_OP_SFPCONFIG(0x310, 4, 1)", "write sfpu[4]&ffffffff=310"},
    {"TT_OP_SFPCONFIG(0x770, 8, 1)", "write sfpu[8]&00000fff=770"},
    {"TT_OP_SFPCONFIG(0, 9, 0)", ""},
    {"TT_OP_SFPCONFIG(0, 12, 0)", "write sfpu[12]&ffffffff=?"},
    {"TT_OP_SFPCONFIG(0, 11, 1)", "write sfpu[11]&ffffffff=bf800000"},
    {"TT_OP_SFPCONFIG(0x5555, 11, 8)", "write sfpu[11]&ffffffff=?"},
    {"TT_OP_SFPCONFIG(0x100, 15, 1)", "write sfpu[15]&0000ffff=100"},
    {"TT_OP_SFPCONFIG(0x100, 15, 3)", "write sfpu[15]&00000100=100"},
    {"TT_OP_SFPCONFIG(0x100, 15, 5)", "write sfpu[15]&0000feff=0"},
    {"TT_OP_SFPCONFIG(0x100, 15, 7)", "write sfpu[15]&00000100=?"},
    {"TT_OP_SFPLOADI(13, 2, 5)", "write sfpu[1]&ffffffff=71d20005"},
    {"TT_OP_SFPLOADI(3, 2, 5)", ""},
    {"TT_OP_SFPMAD(11, 12, 14, 2, 0)", "read sfpu[11]; read sfpu[12]; read sfpu[14]"},
    {"TT_OP_SFPMAD(0, 1, 2, 13, 0)", "write sfpu[1]&ffffffff=840012d0"},
    {"TT_OP_SFPMAD(0, 1, 2, 3, 4)", "read sfpu[*]"},
    {"TT_OP_SFPMOV(0, 12, 1, 0)", "read sfpu[12]"},
    {"TT_OP_SFPMOV(0, 15, 1, 8)", "read sfpu[15]"},
    {"TT_OP_SFPMOV(0, 9, 1, 8)", ""},
    {"TT_OP_SFPSWAP(0, 1, 11, 1)", "read sfpu[11]"},
    {"TT_OP_SFPSHFT2(11, 0, 1, 6)", "read sfpu[11]"},
    {"TT_OP_SFPSHFT2(12, 0, 1, 3)", ""},
    {"TT_OP_SFP_STOCH_RND(0, 0, 12, 1, 2, 4)", "read sfpu[12]"},
    {"TT_OP_SFP_STOCH_RND(0, 0, 12, 1, 2, 12)", ""},
});

constexpr auto kWormholeCases = std::to_array<MacroCase>({
    {"TT_OP_SETC16(57, 1)", "write thread[*]&0000ffff=1; write config[*]&ffffffff=?; write mode[*]&00001fff=1"},
    {"TT_OP_SETC16(29, 0x2004)", "write thread[29]&0000ffff=2004; write mode[6]&00001fff=4"},
    {"TT_OP_SETC16(31, 4)", "write thread[31]&0000ffff=4"},
    {"TT_OP_SFPSTORE(11, 0, 3, 0)", "read sfpu[11]; read mode[7]"},
    {"TT_OP_SFPLOAD(1, 0, 2, 0)", "read mode[6]"},
    {"TT_OP_SFPLOAD(12, 0, 2, 0)", "write sfpu[0]&ffffffff=70c08000; read mode[6]"},
    {"TT_OP_SFPLOADMACRO(4, 0, 3, 0)", "read sfpu[5]; read mode[7]"},
    {"TT_OP_WRCFG(4, 0, 200)", "write config[*]&ffffffff=?"},
    {"TT_OP_REG2FLOP(1, 0, 0, 0, 20, 3)", "write config[72]&ffffffff=?"},
    {"TT_OP_REG2FLOP(0, 0, 0, 0, 21, 3)",
     "write config[72]&ffffffff=?; write config[73]&ffffffff=?; "
     "write config[74]&ffffffff=?; write config[75]&ffffffff=?"},
    {"TT_OP_REG2FLOP(1, 0, 0, 0, 110, 3)", kAnywhere},
    {"TT_OP_PACR_SETREG(1, 0, 5, 15, 0, 1, 0)", kAnywhere},
    {"TT_OP_UNPACR_NOP(0, 4)", kAnywhere},
    {"TT_OP_UNPACR_NOP(0, 1)", ""},
    {"TT_OP_SFPAND(12, 1, 2, 1)", ""},
});

constexpr auto kBlackholeCases = std::to_array<MacroCase>({
    {"TT_OP_SETC16(34, 0x2004)", "write thread[34]&0000ffff=2004; write mode[6]&00001fff=4"},
    {"TT_OP_SETC16(23, 4)", "write thread[23]&0000ffff=4"},
    {"TT_OP_SFPSTORE(11, 0, 3, 0)", "read sfpu[11]; read mode[3]"},
    {"TT_OP_SFPLOAD(1, 0, 6, 0)", "read mode[6]"},
    {"TT_OP_SFPLOADMACRO(4, 0, 3, 0)", "read sfpu[5]; read mode[3]"},
    {"TT_OP_SETC16(57, 1)", "write thread[57]&0000ffff=1"},
    {"TT_OP_WRCFG(4, 0, 200)", "write config[200]&ffffffff=?"},
    {"TT_OP_REG2FLOP(1, 0, 0, 0, 20, 3)", "write config[84]&ffffffff=?"},
    {"TT_OP_REG2FLOP(1, 0, 0, 0, 110, 3)", "write config[174]&ffffffff=?"},
    {"TT_OP_PACR_SETREG(1, 0, 0, 0, 0, 0, 1, 0)", kAnywhere},
    {"TT_OP_UNPACR_NOP(0, 0, 0, 0, 0, 0, 1, 0, 0)", ""},
    {"TT_OP_CFGSHIFTMASK(1, 3, 31, 0, 3, 66)", "write config[66]&ffffffff=?"},
    {"TT_OP_STREAMWRCFG(0, 5, 70)", "write config[70]&ffffffff=?"},
    {"TT_OP_STREAMWRCFG(0, 5, 230)", kAnywhere},
    {"TT_OP_RESOURCEDECL(1, 1, 1)", kAnywhere},
    {"TT_OP_SFPAND(12, 1, 2, 1)", "read sfpu[12]"},
    {"TT_OP_SFPARECIP(12, 11, 1, 1)", "read sfpu[12]; read sfpu[11]"},
    {"TT_OP_SFPARECIP(12, 11, 1, 0)", "read sfpu[11]"},
    {"TT_OP_SFPGT(0, 1, 11, 1)", "read sfpu[11]"},
});

void ExpectEffects(const std::span<const MacroCase> cases, const Architecture architecture) {
    for (const auto& [macro, effects] : cases) {
        EXPECT_EQ(Decode(macro, architecture), effects) << macro;
    }
}

TEST(HardwareEffectTest, ClassifiesExactlyTheOpcodesOfTtMetal) {
    std::array<std::string_view, kOpcodeCount> expected{};
    for (const auto& [opcode, mnemonic] : fixture::kSharedOpcodes) {
        expected[opcode] = mnemonic;
    }
    for (const auto architecture : kArchitectures) {
        if (architecture == Architecture::kBlackhole) {
            for (const auto& [opcode, mnemonic] : fixture::kBlackholeOnlyOpcodes) {
                expected[opcode] = mnemonic;
            }
        }
        for (std::uint32_t opcode{0}; opcode < kOpcodeCount; ++opcode) {
            const bool is_assigned{!expected[opcode].empty()};
            Effects effects;
            EXPECT_EQ(InstructionMnemonic(static_cast<std::uint8_t>(opcode), architecture), expected[opcode]);
            EXPECT_EQ(
                AppendInstructionEffects({.known = kAllBits, .bits = opcode << 24}, architecture, effects), is_assigned)
                << opcode;
            EXPECT_TRUE(is_assigned || Describe(effects) == kAnywhere) << opcode;
        }
    }
}

TEST(HardwareEffectTest, DecodesWordsOfTheTtMetalMacros) {
    ExpectEffects(kSharedCases, Architecture::kWormhole);
    ExpectEffects(kSharedCases, Architecture::kBlackhole);
    ExpectEffects(kWormholeCases, Architecture::kWormhole);
    ExpectEffects(kBlackholeCases, Architecture::kBlackhole);
}

TEST(HardwareEffectTest, SfpuInstructionsUseTheDataRegistersOfTheirMode) {
    constexpr auto kShared = std::to_array<MacroCase>({
        {"TT_OP_SFPLOAD(2, 0, 3, 0)", "read, write 2"},
        {"TT_OP_SFPSTORE(2, 0, 3, 0)", "read 2, write"},
        {"TT_OP_SFPIADD(0, 1, 2, 4)", "read 1 2, write 2"},
        {"TT_OP_SFPIADD(5, 1, 2, 5)", "read 1, write 2"},
        {"TT_OP_SFPSHFT(0, 1, 2, 0)", "read 1 2, write 2"},
        {"TT_OP_SFPSHFT(3, 0, 2, 1)", "read 2, write 2"},
        {"TT_OP_SFPMAD(0, 1, 2, 3, 0)", "read 0 1 2, write 3"},
        {"TT_OP_SFPMAD(0, 1, 2, 3, 4)", "read any 1 2, write 3"},
        {"TT_OP_SFPMAD(0, 1, 2, 3, 8)", "read 0 1 2, write any"},
        {"TT_OP_SFPMULI(0x3f80, 2, 0)", "read 2, write 2"},
        {"TT_OP_SFPSWAP(0, 1, 2, 1)", "read 1 2, write 2 1"},
        {"TT_OP_SFPSWAP(0, 2, 12, 1)", "read, write"},
        {"TT_OP_SFPSETCC(0, 1, 0, 0)", "read 1, write"},
        {"TT_OP_SFPSETCC(1, 2, 0, 1)", "read, write"},
        {"TT_OP_SFPCONFIG(0, 12, 0)", "read 0, write"},
        {"TT_OP_SFPCONFIG(0x310, 4, 1)", "read, write"},
        {"TT_OP_SFPLOADMACRO(4, 0, 3, 0)", "read, write 0"},
        {"TT_OP_SFPLOADMACRO(7, 0, 3, 1)", "read, write 7"},
        {"TT_OP_SFPLUTFP32(3, 2)", "read 0 1 2 3 4 5 6, write 3"},
        {"TT_OP_SFPSHFT2(11, 0, 1, 6)", "read, write 1"},
        {"TT_OP_SFPSHFT2(0, 0, 0, 0)", "read 0 1 2 3, write any"},
        {"TT_OP_SFPMOV(0, 3, 1, 0)", "read 3, write 1"},
        {"TT_OP_SFPMOV(0, 9, 4, 0)", "read, write 4"},
        {"TT_OP_SFPMOV(0, 9, 1, 8)", "read, write 1"},
        {"TT_OP_SFPTRANSP(0, 0, 0, 0)", "read, write"},
    });
    for (const auto architecture : kArchitectures) {
        for (const auto& [macro, registers] : kShared) {
            EXPECT_EQ(DataRegistersOf(macro, architecture), registers) << macro;
        }
    }
    EXPECT_EQ(DataRegistersOf("TT_OP_SFPAND(12, 1, 2, 1)", Architecture::kWormhole), "read 1 2, write 2");
    EXPECT_EQ(DataRegistersOf("TT_OP_SFPAND(12, 1, 2, 1)", Architecture::kBlackhole), "read 1, write 2");
    EXPECT_EQ(DataRegistersOf("TT_OP_SFPGT(0, 1, 2, 1)", Architecture::kBlackhole), "read 1 2, write");
    EXPECT_EQ(DataRegistersOf("TT_OP_SFPGT(0, 1, 2, 8)", Architecture::kBlackhole), "read 1 2, write 2");
}

TEST(HardwareEffectTest, ReportsBothMeaningsOfADestinationThatMayBeATemplate) {
    EXPECT_EQ(
        Decode("TT_OP_SFPSTORE(12, 0, 3, 0)", Architecture::kWormhole),
        "write sfpu[0]&ffffffff=72c0c000; read sfpu[12]; read mode[7]");
    EXPECT_EQ(
        Decode("TT_OP_SFPSTORE(12, 0, 3, 0)", Architecture::kBlackhole),
        "write sfpu[0]&ffffffff=72c06000; read sfpu[12]; read mode[3]");
}

TEST(HardwareEffectTest, KeepsWhatAPartiallyKnownWordDetermines) {
    struct PartialCase {
        std::string_view macro;
        std::uint32_t unknown;
        std::string_view effects;
    };
    constexpr auto kCases = std::to_array<PartialCase>({
        {"TT_OP_SETC16(2, 5)", 0x1, "write thread[2]&0000ffff=?"},
        {"TT_OP_SETC16(2, 5)",
         0x10000,
         "write thread[*]&0000ffff=5; write config[*]&ffffffff=?; write mode[*]&00001fff=5"},
        {"TT_OP_SETC16(29, 5)", 0x1, "write thread[29]&0000ffff=?; write mode[6]&00001fff=?"},
        {"TT_OP_SFPLOAD(1, 0, 2, 0)", 0x4000, "read mode[*]"},
        {"TT_OP_WRCFG(4, 0, 70)", 0x3f0000, "write config[70]&ffffffff=?"},
        {"TT_OP_WRCFG(4, 0, 70)",
         0x8000,
         "write config[68]&ffffffff=?; write config[69]&ffffffff=?; "
         "write config[70]&ffffffff=?; write config[71]&ffffffff=?"},
        {"TT_OP_RMWCIB1(0x0f, 0x35, 9)", 0x100000, "write config[9]&00001f00=?"},
        {"TT_OP_RMWCIB1(0x0f, 0x35, 9)", 0x8000, "write config[9]&00000f00=500"},
        {"TT_OP_REPLAY(16, 4, 0, 1)", 0x1, "write replay[16]&ffffffff=4; read replay[16]=4"},
        {"TT_OP_SFPMAD(11, 12, 14, 2, 0)", 0x7000, "read sfpu[11]; read sfpu[*]; read sfpu[14]"},
        {"TT_OP_SFPLOADI(3, 2, 5)", 0x700000, ""},
        {"TT_OP_SFPLOADI(13, 2, 5)", 0xffff, "write sfpu[1]&ffffffff=?"},
        {"TT_OP_SFPLOADI(13, 2, 5)", 0x100000, "write sfpu[*]&ffffffff=?"},
    });
    for (const auto& [macro, unknown, effects] : kCases) {
        EXPECT_EQ(Decode(macro, Architecture::kWormhole, unknown), effects) << macro << ' ' << unknown;
    }
}

TEST(HardwareEffectTest, SequencesUseTemplatesAndOptions) {
    static_assert(RegistersUsedBySequence(0x00000000) == 0);
    static_assert(RegistersUsedBySequence(0x00020202) == 0);
    static_assert(RegistersUsedBySequence(0x00000084) == 0x001);
    static_assert(RegistersUsedBySequence(0x00c50084) == 0x003);
    static_assert(RegistersUsedBySequence(0x0000000f) == 0x108);
    static_assert(RegistersUsedBySequence(0x03000000) == 0x100);
}

TEST(HardwareEffectTest, UnknownBitsNeitherDropNorPromiseAnEffect) {
    constexpr auto kPayloads =
        std::to_array<std::uint32_t>({0x000000, 0xffffff, 0xcccccc, 0xbbbbbb, 0x04c0c5, 0x208041});
    for (const auto architecture : kArchitectures) {
        llvm::SmallVector<std::uint32_t, 0> words;
        for (const auto& encoded : WordsOf(architecture)) {
            words.push_back(encoded.word);
        }
        for (std::uint32_t opcode{0}; opcode < kOpcodeCount; ++opcode) {
            for (const auto payload : kPayloads) {
                words.push_back((opcode << 24) | payload);
            }
        }
        for (const auto word : words) {
            Effects exact;
            const bool is_assigned{AppendInstructionEffects({.known = kAllBits, .bits = word}, architecture, exact)};
            for (unsigned width{1}; width <= kWordBits; ++width) {
                for (unsigned shift{0}; shift + width <= kWordBits; ++shift) {
                    const std::uint32_t known{~((kAllBits >> (kWordBits - width)) << shift)};
                    Effects wide;
                    const bool is_wide_assigned{
                        AppendInstructionEffects({.known = known, .bits = word & known}, architecture, wide)};
                    ASSERT_LE(is_wide_assigned, is_assigned);
                    ASSERT_TRUE(
                        std::ranges::all_of(
                            exact,
                            [&](const HardwareEffect& effect) {
                                return std::ranges::any_of(
                                    wide, [&](const HardwareEffect& candidate) { return Covers(candidate, effect); });
                            }))
                        << std::hex << word << " known " << known << ": " << Describe(wide) << " misses "
                        << Describe(exact);
                    ASSERT_TRUE(
                        std::ranges::all_of(
                            wide,
                            [&](const HardwareEffect& effect) {
                                return !effect.is_certain ||
                                       std::ranges::any_of(exact, [&](const HardwareEffect& candidate) {
                                           return candidate.is_certain && candidate.space == effect.space &&
                                                  candidate.access == effect.access &&
                                                  candidate.address == effect.address;
                                       });
                            }))
                        << std::hex << word << " known " << known << ": " << Describe(wide) << " promises more than "
                        << Describe(exact);
                }
            }
        }
    }
}

}  // namespace
}  // namespace tt::lint::contract
