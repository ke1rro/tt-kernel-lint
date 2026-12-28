#include "ttkl/contract/hardware_effect.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "llvm/ADT/SmallVector.h"

namespace tt::lint::contract {
namespace {

using NibbleSet = std::uint16_t;

enum class Availability : std::uint8_t { kShared, kWormholeOnly, kBlackholeOnly };

enum class Effect : std::uint8_t {
    kVolatile,
    kAnywhere,
    kMacroRun,
    kMacroMask,
    kReplay,
    kThreadConfig,
    kConfigFromGpr,
    kConfigByte,
    kConfigShift,
    kConfigFromStream,
    kConfigFromThcon,
    kConfigFromMover,
    kStoreRegister,
    kStoreIndirect,
    kUnpackerNop,
    kSfpu,
    kSfpuMove,
    kSfpuSwap,
    kSfpuLaneShift,
    kSfpuConfig,
    kSfpuLoadMacro,
};

constexpr std::uint8_t kSourceA{1};
constexpr std::uint8_t kSourceB{2};
constexpr std::uint8_t kSourceC{4};
constexpr std::uint8_t kSourceDestination{8};
constexpr NibbleSet kEveryNibble{0xffff};
constexpr NibbleSet kNoNibble{0};
constexpr NibbleSet kEvenModes{0x5555};
constexpr NibbleSet kDataRegisters{0x00ff};

struct Operands {
    std::uint8_t sources{0};
    NibbleSet source_b_modes{kEveryNibble};
    std::uint8_t destination_shift{4};
    NibbleSet source_c_modes{kEveryNibble};
    /** Modes in which the instruction reads the data register that it writes. */
    NibbleSet merge_modes{kNoNibble};
    /** Modes in which the instruction writes its destination. */
    NibbleSet result_modes{kEveryNibble};
    /** Data registers that the instruction reads without naming them. */
    NibbleSet implicit_reads{kNoNibble};
    /** Modes in which only LReg[0] to LReg[3] of `implicit_reads` are read. */
    NibbleSet short_lookup_modes{kNoNibble};
    /** Whether the instruction moves the Dst counter by an address mode. */
    bool uses_address_mode{false};
};

constexpr Operands kControl{.result_modes = kNoNibble};
constexpr Operands kNoSource{};
constexpr Operands kUnary{.sources = kSourceC};
constexpr Operands kTest{.sources = kSourceC, .source_c_modes = 0x0055, .result_modes = kNoNibble};
constexpr Operands kMerge{.sources = kSourceC, .merge_modes = kEveryNibble};
constexpr Operands kMergeUnlessImmediate{.sources = kSourceC, .merge_modes = kEvenModes};
constexpr Operands kShift{.sources = kSourceC, .source_c_modes = 0xf5f5, .merge_modes = 0x5f5f};
constexpr Operands kMultiplyAdd{.sources = kSourceA | kSourceB | kSourceC};
constexpr Operands kInPlace{.sources = kSourceDestination, .merge_modes = kEveryNibble};
constexpr Operands kExchange{.sources = kSourceC | kSourceDestination, .merge_modes = kEveryNibble};
constexpr Operands kCompare{
    .sources = kSourceC | kSourceDestination, .merge_modes = kEveryNibble, .result_modes = 0xff00};
constexpr Operands kLaneShift{
    .sources = kSourceB | kSourceC, .source_b_modes = 0xffe0, .source_c_modes = 0xffbc, .result_modes = 0xfff8};
constexpr Operands kMove{.sources = kSourceC, .source_c_modes = 0x00ff};
constexpr Operands kRound{.sources = kSourceB | kSourceC, .source_b_modes = 0x0030};
constexpr Operands kBitwise{.sources = kSourceB | kSourceC, .source_b_modes = 0xaaaa, .merge_modes = kEvenModes};
constexpr Operands kReciprocal{.sources = kSourceB | kSourceC, .source_b_modes = 0x0002};
constexpr Operands kLoadImmediate{.destination_shift = 20};
constexpr Operands kLoad{.destination_shift = 20, .uses_address_mode = true};
constexpr Operands kStore{
    .sources = kSourceDestination,
    .destination_shift = 20,
    .merge_modes = kEveryNibble,
    .result_modes = kNoNibble,
    .uses_address_mode = true};
constexpr Operands kLookup{.destination_shift = 20, .implicit_reads = 0x000f};
constexpr Operands kWideLookup{.implicit_reads = 0x007f, .short_lookup_modes = 0x0400};

struct Instruction {
    std::uint8_t opcode;
    std::string_view mnemonic;
    Effect effect{Effect::kVolatile};
    Operands operands{};
    Availability availability{Availability::kShared};
};

constexpr auto kInstructions = std::to_array<Instruction>({
    {0x01, "MOP", Effect::kMacroRun},
    {0x02, "NOP"},
    {0x03, "MOP_CFG", Effect::kMacroMask},
    {0x04, "REPLAY", Effect::kReplay},
    {0x05, "RESOURCEDECL", Effect::kAnywhere, kNoSource, Availability::kBlackholeOnly},
    {0x08, "MOVD2A"},
    {0x09, "MOVDBGA2D"},
    {0x0a, "MOVD2B"},
    {0x0b, "MOVB2A"},
    {0x0c, "MOVDBGB2D", Effect::kVolatile, kNoSource, Availability::kBlackholeOnly},
    {0x10, "ZEROACC"},
    {0x11, "ZEROSRC"},
    {0x12, "MOVA2D"},
    {0x13, "MOVB2D"},
    {0x14, "TRNSPSRCA"},
    {0x15, "RAREB"},
    {0x16, "TRNSPSRCB"},
    {0x17, "SHIFTXA"},
    {0x18, "SHIFTXB"},
    {0x1a, "SETASHRMH0", Effect::kAnywhere},
    {0x1b, "SETASHRMH1", Effect::kAnywhere},
    {0x1c, "SETASHRMV", Effect::kAnywhere},
    {0x1d, "SETPKEDGOF", Effect::kAnywhere},
    {0x1e, "SETASHRMH", Effect::kAnywhere},
    {0x21, "CLREXPHIST"},
    {0x22, "CONV3S1"},
    {0x23, "CONV3S2"},
    {0x24, "MPOOL3S1"},
    {0x25, "APOOL3S1"},
    {0x26, "MVMUL"},
    {0x27, "ELWMUL"},
    {0x28, "ELWADD"},
    {0x29, "DOTPV"},
    {0x30, "ELWSUB"},
    {0x31, "MPOOL3S2"},
    {0x32, "APOOL3S2"},
    {0x33, "GMPOOL"},
    {0x34, "GAPOOL"},
    {0x35, "GATESRCRST"},
    {0x36, "CLEARDVALID"},
    {0x37, "SETRWC"},
    {0x38, "INCRWC"},
    {0x39, "SETIBRWC"},
    {0x3a, "MFCONV3S1"},
    {0x40, "XMOV", Effect::kConfigFromMover},
    {0x41, "PACR"},
    {0x42, "UNPACR"},
    {0x43, "UNPACR_NOP", Effect::kUnpackerNop, kNoSource, Availability::kWormholeOnly},
    {0x43, "UNPACR_NOP", Effect::kVolatile, kNoSource, Availability::kBlackholeOnly},
    {0x44, "RSTDMA", Effect::kAnywhere},
    {0x45, "SETDMAREG"},
    {0x46, "FLUSHDMA"},
    {0x48, "REG2FLOP", Effect::kConfigFromThcon},
    {0x49, "LOADIND"},
    {0x4a, "PACR_SETREG", Effect::kAnywhere},
    {0x4b, "TBUFCMD", Effect::kAnywhere},
    {0x50, "SETADC"},
    {0x51, "SETADCXY"},
    {0x52, "INCADCXY"},
    {0x53, "ADDRCRXY"},
    {0x54, "SETADCZW"},
    {0x55, "INCADCZW"},
    {0x56, "ADDRCRZW"},
    {0x57, "SETDVALID"},
    {0x58, "ADDDMAREG"},
    {0x59, "SUBDMAREG"},
    {0x5a, "MULDMAREG"},
    {0x5b, "BITWOPDMAREG"},
    {0x5c, "SHIFTDMAREG"},
    {0x5d, "CMPDMAREG"},
    {0x5e, "SETADCXX"},
    {0x60, "DMANOP"},
    {0x61, "ATINCGET"},
    {0x62, "ATINCGETPTR"},
    {0x63, "ATSWAP"},
    {0x64, "ATCAS"},
    {0x66, "STOREIND", Effect::kStoreIndirect},
    {0x67, "STOREREG", Effect::kStoreRegister},
    {0x68, "LOADREG"},
    {0x70, "SFPLOAD", Effect::kSfpu, kLoad},
    {0x71, "SFPLOADI", Effect::kSfpu, kLoadImmediate},
    {0x72, "SFPSTORE", Effect::kSfpu, kStore},
    {0x73, "SFPLUT", Effect::kSfpu, kLookup},
    {0x74, "SFPMULI", Effect::kSfpu, kInPlace},
    {0x75, "SFPADDI", Effect::kSfpu, kInPlace},
    {0x76, "SFPDIVP2", Effect::kSfpu, kUnary},
    {0x77, "SFPEXEXP", Effect::kSfpu, kUnary},
    {0x78, "SFPEXMAN", Effect::kSfpu, kUnary},
    {0x79, "SFPIADD", Effect::kSfpu, kMergeUnlessImmediate},
    {0x7a, "SFPSHFT", Effect::kSfpu, kShift},
    {0x7b, "SFPSETCC", Effect::kSfpu, kTest},
    {0x7c, "SFPMOV", Effect::kSfpuMove},
    {0x7d, "SFPABS", Effect::kSfpu, kUnary},
    {0x7e, "SFPAND", Effect::kSfpu, kMerge, Availability::kWormholeOnly},
    {0x7e, "SFPAND", Effect::kSfpu, kBitwise, Availability::kBlackholeOnly},
    {0x7f, "SFPOR", Effect::kSfpu, kMerge, Availability::kWormholeOnly},
    {0x7f, "SFPOR", Effect::kSfpu, kBitwise, Availability::kBlackholeOnly},
    {0x80, "SFPNOT", Effect::kSfpu, kUnary},
    {0x81, "SFPLZ", Effect::kSfpu, kUnary},
    {0x82, "SFPSETEXP", Effect::kSfpu, kMergeUnlessImmediate},
    {0x83, "SFPSETMAN", Effect::kSfpu, kMergeUnlessImmediate},
    {0x84, "SFPMAD", Effect::kSfpu, kMultiplyAdd},
    {0x85, "SFPADD", Effect::kSfpu, kMultiplyAdd},
    {0x86, "SFPMUL", Effect::kSfpu, kMultiplyAdd},
    {0x87, "SFPPUSHC", Effect::kSfpu, kControl},
    {0x88, "SFPPOPC", Effect::kSfpu, kControl},
    {0x89, "SFPSETSGN", Effect::kSfpu, kMergeUnlessImmediate},
    {0x8a, "SFPENCC", Effect::kSfpu, kControl},
    {0x8b, "SFPCOMPC", Effect::kSfpu, kControl},
    {0x8c, "SFPTRANSP", Effect::kSfpu, kControl},
    {0x8d, "SFPXOR", Effect::kSfpu, kMerge},
    {0x8e, "SFP_STOCH_RND", Effect::kSfpu, kRound},
    {0x8f, "SFPNOP", Effect::kSfpu, kControl},
    {0x90, "SFPCAST", Effect::kSfpu, kUnary},
    {0x91, "SFPCONFIG", Effect::kSfpuConfig},
    {0x92, "SFPSWAP", Effect::kSfpuSwap, kExchange},
    {0x93, "SFPLOADMACRO", Effect::kSfpuLoadMacro},
    {0x94, "SFPSHFT2", Effect::kSfpuLaneShift, kLaneShift},
    {0x95, "SFPLUTFP32", Effect::kSfpu, kWideLookup},
    {0x96, "SFPLE", Effect::kSfpu, kCompare, Availability::kBlackholeOnly},
    {0x97, "SFPGT", Effect::kSfpu, kCompare, Availability::kBlackholeOnly},
    {0x98, "SFPMUL24", Effect::kSfpu, kMultiplyAdd, Availability::kBlackholeOnly},
    {0x99, "SFPARECIP", Effect::kSfpu, kReciprocal, Availability::kBlackholeOnly},
    {0xa0, "ATGETM"},
    {0xa1, "ATRELM"},
    {0xa2, "STALLWAIT"},
    {0xa3, "SEMINIT"},
    {0xa4, "SEMPOST"},
    {0xa5, "SEMGET"},
    {0xa6, "SEMWAIT"},
    {0xa7, "STREAMWAIT", Effect::kVolatile, kNoSource, Availability::kBlackholeOnly},
    {0xb0, "WRCFG", Effect::kConfigFromGpr},
    {0xb1, "RDCFG"},
    {0xb2, "SETC16", Effect::kThreadConfig},
    {0xb3, "RMWCIB0", Effect::kConfigByte},
    {0xb4, "RMWCIB1", Effect::kConfigByte},
    {0xb5, "RMWCIB2", Effect::kConfigByte},
    {0xb6, "RMWCIB3", Effect::kConfigByte},
    {0xb7, "STREAMWRCFG", Effect::kConfigFromStream, kNoSource, Availability::kBlackholeOnly},
    {0xb8, "CFGSHIFTMASK", Effect::kConfigShift, kNoSource, Availability::kBlackholeOnly},
});

constexpr std::size_t kOpcodeCount{256};
constexpr std::uint8_t kUnassigned{0xff};
static_assert(kInstructions.size() < kUnassigned);

consteval std::array<std::uint8_t, kOpcodeCount> IndexInstructions(const Availability exclusive) {
    std::array<std::uint8_t, kOpcodeCount> index{};
    index.fill(kUnassigned);
    for (std::size_t row{0}; row < kInstructions.size(); ++row) {
        const auto availability{kInstructions[row].availability};
        if (availability == Availability::kShared || availability == exclusive) {
            index[kInstructions[row].opcode] = static_cast<std::uint8_t>(row);
        }
    }
    return index;
}

constexpr auto kWormholeIndex{IndexInstructions(Availability::kWormholeOnly)};
constexpr auto kBlackholeIndex{IndexInstructions(Availability::kBlackholeOnly)};

const Instruction* FindInstruction(const std::uint32_t opcode, const Architecture architecture) {
    const auto& index{architecture == Architecture::kWormhole ? kWormholeIndex : kBlackholeIndex};
    const auto row{index[opcode]};
    return row == kUnassigned ? nullptr : &kInstructions[row];
}

struct ConfigurationLayout {
    std::uint32_t bank_words;
    std::uint32_t thread_words;
    std::uint32_t thcon_base;
    std::uint32_t global_base;
    std::uint32_t address_modes;
    unsigned address_mode_shift;
    std::uint32_t address_mode_mask;
    std::uint32_t first_sfpu_address_mode;
};

constexpr ConfigurationLayout kWormholeLayout{
    .bank_words = 188,
    .thread_words = 57,
    .thcon_base = 52,
    .global_base = 152,
    .address_modes = 23,
    .address_mode_shift = 14,
    .address_mode_mask = 3,
    .first_sfpu_address_mode = 4};
constexpr ConfigurationLayout kBlackholeLayout{
    .bank_words = 224,
    .thread_words = 68,
    .thcon_base = 64,
    .global_base = 180,
    .address_modes = 28,
    .address_mode_shift = 13,
    .address_mode_mask = 7,
    .first_sfpu_address_mode = 0};

constexpr std::uint32_t kStateResetWord{4};
constexpr std::uint32_t kBankSelectWord{0};
constexpr std::uint32_t kMacroMaskWord{9};
constexpr std::uint32_t kHalfWord{0xffff};
constexpr std::uint32_t kReplaySlots{32};
constexpr std::uint32_t kFirstByteOpcode{0xb3};
constexpr std::uint32_t kFirstTemplateDestination{12};
constexpr std::uint32_t kDataRegisterCount{8};
constexpr std::uint32_t kAddressModes{8};
constexpr std::uint32_t kDstMovement{0x1fff};
constexpr NibbleSet kExecutedDestinations{0x0fff};
constexpr std::uint32_t kFirstSequence{4};
constexpr std::uint32_t kMacroOptions{8};
constexpr std::uint32_t kFirstConstant{11};
constexpr std::uint32_t kLaneConfig{15};
constexpr NibbleSet kSequences{0x00f0};
constexpr NibbleSet kConstants{0x7800};
constexpr NibbleSet kReadableConfig{0x81ff};
constexpr NibbleSet kWritableConfig{0xf9ff};
constexpr NibbleSet kIndirectSourceModes{0xf0f0};
constexpr auto kDefaultConstants = std::to_array<std::uint32_t>({0xbf800000, 0x3b000000, 0xbf2cc4c7, 0xbeb08ff9});

class Decoder {
    InstructionWord word_;
    const ConfigurationLayout& layout_;
    llvm::SmallVectorImpl<HardwareEffect>& effects_;

    [[nodiscard]] bool MayEqual(const unsigned shift, const std::uint32_t mask, const std::uint32_t value) const {
        return (((word_.bits >> shift) ^ value) & (word_.known >> shift) & mask) == 0;
    }

    [[nodiscard]] NibbleSet PossibleNibbles(const unsigned shift) const {
        std::uint32_t nibbles{0};
        for (std::uint32_t value{0}; value < 16; ++value) {
            nibbles |= static_cast<std::uint32_t>(MayEqual(shift, 0xf, value)) << value;
        }
        return static_cast<NibbleSet>(nibbles);
    }

    void AppendAnywhere() { effects_.push_back({}); }

    void AppendAccess(
        const StateSpace space, const AccessKind access, const std::optional<std::uint32_t> address = std::nullopt) {
        effects_.push_back({.space = space, .access = access, .address = address, .value = std::nullopt});
    }

    void AppendConfigWords(const std::optional<std::uint32_t> index, const bool is_wide) {
        if (!index || *index >= layout_.bank_words) {
            AppendAccess(StateSpace::kConfig, AccessKind::kWrite);
            return;
        }
        const std::uint32_t first{is_wide ? *index & ~3U : *index};
        const std::uint32_t last{is_wide ? first + 3 : first};
        for (std::uint32_t address{first}; address <= last; ++address) {
            AppendAccess(StateSpace::kConfig, AccessKind::kWrite, address);
        }
        if (first <= kStateResetWord && kStateResetWord <= last) {
            AppendAccess(StateSpace::kConfig, AccessKind::kWrite);
        }
    }

    void AppendConfigByte(const std::uint32_t opcode) {
        const std::uint32_t byte_mask{((word_.bits | ~word_.known) >> 16) & 0xff};
        if (byte_mask == 0) {
            return;
        }
        const unsigned byte_shift{8 * (opcode - kFirstByteOpcode)};
        const auto index{word_.Field(0, 0xff)};
        const bool is_determined{word_.Field(16, 0xff).has_value() && ((word_.known >> 8) & byte_mask) == byte_mask};
        effects_.push_back(
            {.space = StateSpace::kConfig,
             .access = AccessKind::kWrite,
             .address = index && *index < layout_.bank_words ? index : std::nullopt,
             .mask = byte_mask << byte_shift,
             .value = is_determined ? std::optional{((word_.bits >> 8) & byte_mask) << byte_shift} : std::nullopt});
    }

    void AppendThreadConfig() {
        const auto index{word_.Field(16, 0xff)};
        const auto address{index && *index < layout_.thread_words ? index : std::nullopt};
        effects_.push_back(
            {.space = StateSpace::kThreadConfig,
             .access = AccessKind::kWrite,
             .address = address,
             .mask = kHalfWord,
             .value = word_.Field(0, kHalfWord)});
        if (!address || *address == kBankSelectWord) {
            AppendAccess(StateSpace::kConfig, AccessKind::kWrite);
        }
        if (!address || (*address >= layout_.address_modes && *address - layout_.address_modes < kAddressModes)) {
            effects_.push_back(
                {.space = StateSpace::kAddressMode,
                 .access = AccessKind::kWrite,
                 .address = address ? std::optional{*address - layout_.address_modes} : std::nullopt,
                 .mask = kDstMovement,
                 .value = word_.Field(0, kDstMovement),
                 .is_certain = address.has_value()});
        }
    }

    void AppendAddressModeRead(const bool is_executed) {
        const auto field{word_.Field(layout_.address_mode_shift, layout_.address_mode_mask)};
        AppendAccess(
            StateSpace::kAddressMode,
            AccessKind::kRead,
            field ? std::optional{layout_.first_sfpu_address_mode + *field} : std::nullopt);
        effects_.back().is_certain = is_executed && field.has_value();
    }

    void AppendStreamConfig() {
        const auto index{word_.Field(0, 0x7ff)};
        if (!index || *index >= layout_.bank_words) {
            AppendAnywhere();
            return;
        }
        AppendConfigWords(index, false);
    }

    void AppendThconConfig() {
        if (word_.Field(21, 1) == 1U) {
            return;
        }
        const auto index{word_.Field(6, 0x7f)};
        if (word_.Field(20, 3) != 0U || !index || *index >= layout_.global_base - layout_.thcon_base) {
            AppendAnywhere();
            return;
        }
        AppendConfigWords(layout_.thcon_base + *index, MayEqual(22, 3, 0));
    }

    void AppendReplay() {
        constexpr std::uint32_t kCountMask{0x3f};
        const auto first{word_.Field(14, 0x1f)};
        const auto count{word_.Field(4, kCountMask)};
        const std::uint32_t slots{count.value_or(0) == 0 ? kReplaySlots : *count};
        const bool is_determined{first && count && *first + slots <= kReplaySlots};
        for (const auto access : {AccessKind::kWrite, AccessKind::kRead}) {
            if (MayEqual(0, 1, access == AccessKind::kWrite ? 1 : 0)) {
                effects_.push_back(
                    {.space = StateSpace::kReplay,
                     .access = access,
                     .address = is_determined ? first : std::nullopt,
                     .value = is_determined ? std::optional{slots} : std::nullopt});
            }
        }
    }

    void AppendRegister(
        const StateSpace space, const AccessKind access, const NibbleSet registers, const bool is_certain) {
        if (registers != 0) {
            const bool is_determined{std::has_single_bit(registers)};
            const auto lowest{static_cast<std::uint32_t>(std::countr_zero(registers))};
            AppendAccess(space, access, is_determined ? std::optional{lowest} : std::nullopt);
            effects_.back().is_certain = is_determined && is_certain;
        }
    }

    void AppendSfpuAccess(const AccessKind access, const NibbleSet addresses) {
        AppendRegister(StateSpace::kSfpuConfig, access, addresses, false);
    }

    void AppendTemplateWrite(const unsigned destination_shift) {
        const auto templates{static_cast<NibbleSet>(PossibleNibbles(destination_shift) >> kFirstTemplateDestination)};
        if (templates != 0) {
            AppendSfpuAccess(AccessKind::kWrite, templates);
            effects_.back().value = word_.Field(0, ~0U);
        }
    }

    void AppendConstantRead(const unsigned shift) {
        AppendSfpuAccess(AccessKind::kRead, PossibleNibbles(shift) & kConstants);
    }

    void AppendDataAccess(const AccessKind access, const NibbleSet candidates, const bool is_certain) {
        AppendRegister(
            StateSpace::kSfpuData,
            access,
            candidates & kDataRegisters,
            is_certain && (candidates & ~kDataRegisters) == 0);
    }

    void AppendDataAccesses(const AccessKind access, const NibbleSet registers, const bool is_certain) {
        for (std::uint32_t index{0}; index < kDataRegisterCount; ++index) {
            if (((registers >> index) & 1U) != 0) {
                AppendRegister(StateSpace::kSfpuData, access, NibbleSet{1} << index, is_certain);
            }
        }
    }

    [[nodiscard]] bool IsTemplate(const Operands& operands) const {
        return (PossibleNibbles(operands.destination_shift) & kExecutedDestinations) == 0;
    }

    void AppendDataOperands(const Operands& operands) {
        constexpr NibbleSet kIndirectResultModes{0xff00};
        const auto destinations{PossibleNibbles(operands.destination_shift)};
        const auto modes{PossibleNibbles(0)};
        const bool is_executed{(destinations & ~kExecutedDestinations) == 0};
        const auto append{[&](const AccessKind access, const NibbleSet candidates, const NibbleSet valid_modes) {
            if ((modes & valid_modes) != 0) {
                AppendDataAccess(access, candidates, is_executed && (modes & ~valid_modes) == 0);
            }
        }};
        const bool is_multiplication{(operands.sources & kSourceA) != 0};
        if (is_multiplication) {
            append(AccessKind::kRead, PossibleNibbles(16), static_cast<NibbleSet>(~kIndirectSourceModes));
            append(AccessKind::kRead, kDataRegisters, kIndirectSourceModes);
        }
        if ((operands.sources & kSourceB) != 0) {
            append(AccessKind::kRead, PossibleNibbles(12), operands.source_b_modes);
        }
        if ((operands.sources & kSourceC) != 0) {
            append(AccessKind::kRead, PossibleNibbles(8), operands.source_c_modes);
        }
        append(AccessKind::kRead, destinations, operands.merge_modes);
        constexpr NibbleSet kAlwaysRead{0x000f};
        AppendDataAccesses(AccessKind::kRead, operands.implicit_reads & kAlwaysRead, is_executed);
        if ((modes & ~operands.short_lookup_modes) != 0) {
            const bool is_long{(modes & operands.short_lookup_modes) == 0};
            AppendDataAccesses(AccessKind::kRead, operands.implicit_reads & ~kAlwaysRead, is_executed && is_long);
        }
        if (is_multiplication && (modes & kIndirectResultModes) != 0) {
            AppendAccess(StateSpace::kSfpuData, AccessKind::kWrite);
        } else {
            append(AccessKind::kWrite, destinations, operands.result_modes);
        }
    }

    void AppendSwap(const Operands& operands) {
        AppendSfpu(operands);
        if (!IsTemplate(operands)) {
            const bool is_executed{(PossibleNibbles(operands.destination_shift) & ~kExecutedDestinations) == 0};
            AppendDataAccess(AccessKind::kWrite, PossibleNibbles(8), is_executed);
        }
    }

    void AppendLaneShift(const Operands& operands) {
        constexpr NibbleSet kCopyModes{0x0007};
        constexpr NibbleSet kCopied{0x000f};
        AppendSfpu(operands);
        const auto modes{PossibleNibbles(0)};
        if (!IsTemplate(operands) && (modes & kCopyModes) != 0) {
            AppendDataAccesses(AccessKind::kRead, kCopied, (modes & ~kCopyModes) == 0);
            AppendDataAccess(AccessKind::kWrite, kCopied, false);
        }
    }

    void AppendSfpu(const Operands& operands) {
        AppendTemplateWrite(operands.destination_shift);
        const auto modes{PossibleNibbles(0)};
        if ((operands.sources & kSourceA) != 0) {
            AppendConstantRead(16);
            if ((modes & kIndirectSourceModes) != 0) {
                AppendAccess(StateSpace::kSfpuConfig, AccessKind::kRead);
            }
        }
        if ((operands.sources & kSourceB) != 0 && (modes & operands.source_b_modes) != 0) {
            AppendConstantRead(12);
        }
        if ((operands.sources & kSourceC) != 0) {
            AppendConstantRead(8);
        }
        if ((operands.sources & kSourceDestination) != 0) {
            AppendConstantRead(operands.destination_shift);
        }
        if (!IsTemplate(operands)) {
            AppendDataOperands(operands);
        }
        if (operands.uses_address_mode) {
            const auto destinations{PossibleNibbles(operands.destination_shift)};
            AppendAddressModeRead((destinations & ~kExecutedDestinations) == 0);
        }
    }

    void AppendSfpuMove() {
        AppendTemplateWrite(kNoSource.destination_shift);
        const NibbleSet special{MayEqual(3, 1, 1) ? kReadableConfig : NibbleSet{0}};
        const NibbleSet constants{MayEqual(3, 1, 0) ? kConstants : NibbleSet{0}};
        AppendSfpuAccess(AccessKind::kRead, PossibleNibbles(8) & (special | constants));
        if (!IsTemplate(kMove)) {
            AppendDataOperands(kMove);
        }
    }

    void AppendSfpuConfig() {
        constexpr std::uint32_t kImmediate{1};
        constexpr std::uint32_t kLaneMask{8};
        const NibbleSet destinations{static_cast<NibbleSet>(PossibleNibbles(4) & kWritableConfig)};
        if (destinations == 0) {
            return;
        }
        AppendSfpuAccess(AccessKind::kWrite, destinations);
        auto& effect{effects_.back()};
        const auto mode{word_.Field(0, 0xf)};
        if (!effect.address || !mode || (*mode & kImmediate) == 0) {
            return;
        }
        const bool reaches_every_lane{(*mode & kLaneMask) == 0};
        if (*effect.address >= kFirstConstant && *effect.address < kLaneConfig) {
            effect.value =
                reaches_every_lane ? std::optional{kDefaultConstants[*effect.address - kFirstConstant]} : std::nullopt;
        } else if (*effect.address >= kFirstSequence) {
            SetImmediate(effect, *mode & 6, reaches_every_lane);
        }
    }

    void AppendConfigSource() {
        const auto destinations{PossibleNibbles(4)};
        const auto is_immediate{word_.Field(0, 1)};
        if ((destinations & kWritableConfig) != 0 && is_immediate != 1U) {
            AppendDataAccess(AccessKind::kRead, 1, is_immediate && (destinations & ~kWritableConfig) == 0);
        }
    }

    void SetImmediate(HardwareEffect& effect, const std::uint32_t operation, const bool reaches_every_lane) const {
        constexpr std::uint32_t kOr{2};
        constexpr std::uint32_t kAnd{4};
        const auto immediate{word_.Field(8, kHalfWord)};
        const bool is_sequence{*effect.address < kMacroOptions};
        if (!is_sequence) {
            effect.mask = *effect.address == kMacroOptions ? 0xfff : kHalfWord;
        }
        if (!immediate) {
            return;
        }
        if (is_sequence || operation == 0) {
            effect.value = *immediate & effect.mask;
        } else if (operation == kAnd) {
            effect.mask &= ~*immediate;
            effect.value = 0;
        } else {
            effect.mask &= *immediate;
            effect.value = operation == kOr ? std::optional{effect.mask} : std::nullopt;
        }
        if (!reaches_every_lane) {
            effect.value.reset();
        }
    }

    void AppendMacroLoad() {
        const auto macro{word_.Field(22, 3)};
        AppendSfpuAccess(
            AccessKind::kRun, macro ? static_cast<NibbleSet>(1U << (kFirstSequence + *macro)) : kSequences);
        const auto low{word_.Field(20, 3)};
        const auto high{word_.Field(0, 1)};
        AppendAccess(
            StateSpace::kSfpuData, AccessKind::kWrite, low && high ? std::optional{*low | (*high << 2)} : std::nullopt);
        AppendAddressModeRead(true);
    }

public:
    Decoder(
        const InstructionWord word, const ConfigurationLayout& layout, llvm::SmallVectorImpl<HardwareEffect>& effects) :
        word_(word), layout_(layout), effects_(effects) {}

    void Append(const Instruction& instruction) {
        switch (instruction.effect) {
            case Effect::kVolatile: return;
            case Effect::kAnywhere: AppendAnywhere(); return;
            case Effect::kMacroRun:
                effects_.push_back(
                    {.space = StateSpace::kMacroOperation, .access = AccessKind::kRead, .value = word_.Field(23, 1)});
                return;
            case Effect::kMacroMask:
                effects_.push_back(
                    {.space = StateSpace::kMacroOperation,
                     .access = AccessKind::kWrite,
                     .address = kMacroMaskWord,
                     .mask = kHalfWord,
                     .value = word_.Field(0, kHalfWord)});
                return;
            case Effect::kReplay: AppendReplay(); return;
            case Effect::kThreadConfig: AppendThreadConfig(); return;
            case Effect::kConfigFromGpr: AppendConfigWords(word_.Field(0, 0x7ff), MayEqual(15, 1, 1)); return;
            case Effect::kConfigByte: AppendConfigByte(instruction.opcode); return;
            case Effect::kConfigShift: AppendConfigWords(word_.Field(0, 0xff), false); return;
            case Effect::kConfigFromStream: AppendStreamConfig(); return;
            case Effect::kConfigFromThcon: AppendThconConfig(); return;
            case Effect::kConfigFromMover: AppendAccess(StateSpace::kConfig, AccessKind::kWrite); return;
            case Effect::kStoreRegister:
                if (word_.Field(16, 3) != 1U) {
                    AppendAnywhere();
                }
                return;
            case Effect::kStoreIndirect:
                if (word_.Field(23, 1) != 1U && word_.Field(22, 3) != 0U) {
                    AppendAnywhere();
                }
                return;
            case Effect::kUnpackerNop:
                if (MayEqual(0, 7, 4)) {
                    AppendAnywhere();
                }
                return;
            case Effect::kSfpu: AppendSfpu(instruction.operands); return;
            case Effect::kSfpuMove: AppendSfpuMove(); return;
            case Effect::kSfpuSwap: AppendSwap(instruction.operands); return;
            case Effect::kSfpuLaneShift: AppendLaneShift(instruction.operands); return;
            case Effect::kSfpuConfig:
                AppendSfpuConfig();
                AppendConfigSource();
                return;
            case Effect::kSfpuLoadMacro: AppendMacroLoad(); return;
        }
    }
};

}  // namespace

bool AppendInstructionEffects(
    const InstructionWord word, const Architecture architecture, llvm::SmallVectorImpl<HardwareEffect>& effects) {
    const auto opcode{word.Field(24, 0xff)};
    const auto* const instruction{opcode ? FindInstruction(*opcode, architecture) : nullptr};
    if (instruction == nullptr) {
        effects.push_back({});
        return false;
    }
    const auto first{effects.size()};
    Decoder{word, architecture == Architecture::kWormhole ? kWormholeLayout : kBlackholeLayout, effects}.Append(
        *instruction);
    for (auto position{first}; position < effects.size(); ++position) {
        auto& effect{effects[position]};
        effect.is_certain |= word.known == ~0U && effect.address.has_value();
    }
    return true;
}

bool AccessesDestFromSfpu(const InstructionWord word) {
    constexpr std::uint32_t kLoadOpcode{0x70};
    constexpr std::uint32_t kStoreOpcode{0x72};
    constexpr std::uint32_t kLoadMacroOpcode{0x93};
    const auto opcode{word.Field(24, 0xff)};
    return opcode == kLoadOpcode || opcode == kStoreOpcode || opcode == kLoadMacroOpcode;
}

bool BelongsToSfpuCode(const InstructionWord word, const Architecture architecture) {
    constexpr auto kHelpers = std::to_array<std::string_view>(
        {"NOP",
         "DMANOP",
         "SETRWC",
         "INCRWC",
         "SETC16",
         "REPLAY",
         "STALLWAIT",
         "SEMINIT",
         "SEMPOST",
         "SEMGET",
         "SEMWAIT",
         "SETDMAREG",
         "WRCFG",
         "RDCFG",
         "RMWCIB0",
         "RMWCIB1",
         "RMWCIB2",
         "RMWCIB3"});
    const auto opcode{word.Field(24, 0xff)};
    const auto mnemonic{
        opcode ? InstructionMnemonic(static_cast<std::uint8_t>(*opcode), architecture) : std::string_view{}};
    return mnemonic.starts_with("SFP") || std::ranges::find(kHelpers, mnemonic) != kHelpers.end();
}

std::string_view InstructionMnemonic(const std::uint8_t opcode, const Architecture architecture) {
    const auto* const instruction{FindInstruction(opcode, architecture)};
    return instruction == nullptr ? std::string_view{} : instruction->mnemonic;
}

}  // namespace tt::lint::contract
