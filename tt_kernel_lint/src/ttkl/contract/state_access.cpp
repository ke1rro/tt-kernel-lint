#include "ttkl/contract/state_access.hpp"

#include <array>
#include <set>
#include <string_view>
#include <utility>

#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Analysis/AssumptionCache.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/Analysis/ScalarEvolution.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/Support/KnownBits.h"

#include "ttkl/contract/hook.hpp"

namespace tt::lint::contract {
namespace {

using llvm::Instruction;
using llvm::Value;

constexpr std::uint32_t kConfigBase{0xffef0000U};
constexpr std::uint32_t kInstructionBuffer{0xffe40000U};
constexpr std::uint32_t kMacroOperationBase{0xffb80000U};
constexpr std::uint32_t kRegionMask{0xffff0000U};
constexpr std::size_t kMaximumTargets{8};
constexpr unsigned kWordBits{32};
constexpr llvm::StringLiteral kBuiltinPrefix{"__builtin_rvtt_"};

class WordReader {
    const llvm::DataLayout& layout_;
    llvm::TargetLibraryInfoImpl library_;
    llvm::TargetLibraryInfo library_view_;
    mutable llvm::AssumptionCache assumptions_;
    llvm::DominatorTree dominators_;
    llvm::LoopInfo loops_;
    mutable llvm::ScalarEvolution evolution_;

    [[nodiscard]] llvm::KnownBits KnownBitsOf(
        const Value& value, const Instruction& at, const unsigned nested_unions) const {
        constexpr unsigned kMaxNestedUnions{4};
        auto known{llvm::computeKnownBits(&value, layout_, 0, &assumptions_, &at, &dominators_)};
        if (known.isConstant()) {
            return known;
        }
        const auto range{evolution_.getUnsignedRange(evolution_.getSCEV(const_cast<Value*>(&value)))};
        auto result{known.unionWith(range.toKnownBits())};
        const auto* const operation{llvm::dyn_cast<Instruction>(&value)};
        if (operation != nullptr && operation->getOpcode() == Instruction::Or && nested_unions < kMaxNestedUnions) {
            result = result.unionWith(
                KnownBitsOf(*operation->getOperand(0), at, nested_unions + 1) |
                KnownBitsOf(*operation->getOperand(1), at, nested_unions + 1));
        }
        return result.hasConflict() ? known : result;
    }

public:
    explicit WordReader(llvm::Function& function) :
        layout_(function.getParent()->getDataLayout()),
        library_(llvm::Triple(function.getParent()->getTargetTriple())),
        library_view_(library_),
        assumptions_(function),
        dominators_(function),
        loops_(dominators_),
        evolution_(function, library_view_, assumptions_, dominators_, loops_) {}

    [[nodiscard]] InstructionWord Read(const Value& value, const Instruction& at) const {
        if (!value.getType()->isIntegerTy()) {
            return {};
        }
        const auto known{KnownBitsOf(value, at, 0).zextOrTrunc(kWordBits)};
        return {
            static_cast<std::uint32_t>((known.Zero | known.One).getZExtValue()),
            static_cast<std::uint32_t>(known.One.getZExtValue())};
    }

    [[nodiscard]] InstructionWord ReadInstruction(const Value& value, const Instruction& at) const {
        constexpr std::uint32_t kLowHalf{0xffff};
        const auto* const call{llvm::dyn_cast<llvm::CallBase>(&value)};
        const auto* const assembly{
            call != nullptr ? llvm::dyn_cast<llvm::InlineAsm>(call->getCalledOperand()) : nullptr};
        if (assembly == nullptr || !assembly->getAsmString().starts_with("pack ") || call->arg_size() != 2) {
            return Read(value, at);
        }
        const auto low{Read(*call->getArgOperand(0), at)};
        const auto high{Read(*call->getArgOperand(1), at)};
        return {(low.known & kLowHalf) | (high.known << 16U), (low.bits & kLowHalf) | (high.bits << 16U)};
    }
};

class PointerTargets {
    const llvm::DataLayout& layout_;
    std::set<const Value*> visited_;
    bool has_unknown_{false};

    void AddUnknown() {
        is_exact = false;
        has_unknown_ = true;
    }

    void AddOperation(const llvm::Operator& operation, const std::uint32_t offset) {
        switch (operation.getOpcode()) {
            case Instruction::IntToPtr:
            case Instruction::PtrToInt:
            case Instruction::BitCast: Add(operation.getOperand(0), offset); return;
            case Instruction::Add:
            case Instruction::Or: {
                const auto* const step{llvm::dyn_cast<llvm::ConstantInt>(operation.getOperand(1))};
                is_exact &= step != nullptr;
                Add(operation.getOperand(0),
                    step != nullptr ? offset + static_cast<std::uint32_t>(step->getZExtValue()) : offset);
                return;
            }
            default: AddUnknown();
        }
    }

public:
    std::set<std::uint32_t> addresses;
    bool is_exact{true};
    bool is_instruction_buffer{false};
    bool is_program_memory{false};

    explicit PointerTargets(const llvm::DataLayout& layout) : layout_(layout) {}

    [[nodiscard]] bool IsUntraced() const {
        return has_unknown_ || (addresses.empty() && !is_instruction_buffer && !is_program_memory);
    }

    void Add(const Value* const value, const std::uint32_t offset) {
        if (addresses.size() > kMaximumTargets) {
            AddUnknown();
            return;
        }
        if (llvm::isa<llvm::PHINode>(value) && !visited_.insert(value).second) {
            is_exact = false;
            return;
        }
        if (const auto* const number{llvm::dyn_cast<llvm::ConstantInt>(value)}) {
            addresses.insert(static_cast<std::uint32_t>(number->getZExtValue()) + offset);
        } else if (value->getName() == "__instrn_buffer") {
            is_instruction_buffer = true;
        } else if (llvm::isa<llvm::AllocaInst, llvm::GlobalVariable>(value)) {
            is_program_memory = true;
        } else if (const auto* const pointer{llvm::dyn_cast<llvm::GEPOperator>(value)}) {
            llvm::APInt step{layout_.getIndexTypeSizeInBits(pointer->getType()), 0};
            const bool is_constant{pointer->accumulateConstantOffset(layout_, step)};
            is_exact &= is_constant;
            Add(pointer->getPointerOperand(),
                is_constant ? offset + static_cast<std::uint32_t>(step.getZExtValue()) : offset);
        } else if (const auto* const choice{llvm::dyn_cast<llvm::SelectInst>(value)}) {
            Add(choice->getTrueValue(), offset);
            Add(choice->getFalseValue(), offset);
        } else if (const auto* const merge{llvm::dyn_cast<llvm::PHINode>(value)}) {
            for (const auto& incoming : merge->incoming_values()) {
                Add(incoming.get(), offset);
            }
        } else if (const auto* const operation{llvm::dyn_cast<llvm::Operator>(value)}) {
            AddOperation(*operation, offset);
        } else {
            AddUnknown();
        }
    }
};

bool IsTemplateWrite(const HardwareEffect& effect) {
    constexpr std::uint32_t kTemplates{4};
    return effect.space == StateSpace::kSfpuConfig && effect.access == AccessKind::kWrite &&
           effect.address.value_or(0) < kTemplates;
}

enum class AssemblyKind : std::uint8_t { kInstructionWord, kStore, kHarmless, kUnknown };

bool IsHarmless(llvm::StringRef statement) {
    constexpr std::array<llvm::StringLiteral, 13> kHarmless{
        "", "nop", "fence", "ebreak", "lw", "lh", "lhu", "lb", "lbu", "and", "andi", "pack", ".reloc"};
    constexpr llvm::StringLiteral kDataCacheControl{"0x7c0"};
    statement = statement.trim();
    if (statement.starts_with("csrr") && statement.contains(kDataCacheControl)) {
        return true;
    }
    if (statement.consume_front("0:")) {
        statement = statement.ltrim();
    }
    return llvm::is_contained(
        kHarmless, statement.take_until([](const char character) { return llvm::isSpace(character); }));
}

AssemblyKind Classify(const llvm::CallBase& call, const llvm::InlineAsm& assembly) {
    const llvm::StringRef text{assembly.getAsmString()};
    if (text.starts_with(".ttinsn") && call.arg_size() >= 1) {
        return AssemblyKind::kInstructionWord;
    }
    if (text.starts_with("sw ") && call.arg_size() == 2) {
        return AssemblyKind::kStore;
    }
    llvm::SmallVector<llvm::StringRef> statements;
    text.split(statements, '\n');
    return llvm::all_of(statements, IsHarmless) ? AssemblyKind::kHarmless : AssemblyKind::kUnknown;
}

const Instruction* OnlyWriterOf(const Value& place) {
    const Instruction* writer{nullptr};
    for (const auto* const user : place.users()) {
        const auto* const store{llvm::dyn_cast<llvm::StoreInst>(user)};
        const auto* const call{llvm::dyn_cast<llvm::CallBase>(user)};
        const auto* const callee{call != nullptr ? call->getCalledFunction() : nullptr};
        const bool is_result{call != nullptr && call->hasStructRetAttr() && call->getArgOperand(0) == &place};
        const bool only_reads{
            llvm::isa<llvm::LoadInst>(user) ||
            (callee != nullptr &&
             (call->isLifetimeStartOrEnd() || (callee->getName().starts_with(kBuiltinPrefix) && !is_result)))};
        if (only_reads) {
            continue;
        }
        const bool writes{is_result || (store != nullptr && store->getPointerOperand() == &place)};
        if (!writes || writer != nullptr) {
            return nullptr;
        }
        writer = llvm::cast<Instruction>(user);
    }
    return writer;
}

std::optional<std::uint32_t> ImmediateIn(const Value& vector) {
    const auto* place{&vector};
    llvm::SmallPtrSet<const Value*, 4> visited;
    while (llvm::isa<llvm::AllocaInst>(place) && visited.insert(place).second) {
        const auto* const writer{OnlyWriterOf(*place)};
        if (const auto* const store{llvm::dyn_cast_or_null<llvm::StoreInst>(writer)}) {
            const auto* const copied{llvm::dyn_cast<llvm::LoadInst>(store->getValueOperand())};
            if (copied == nullptr) {
                return std::nullopt;
            }
            place = copied->getPointerOperand();
            continue;
        }
        const auto* const call{llvm::dyn_cast_or_null<llvm::CallBase>(writer)};
        const auto* const callee{call != nullptr ? call->getCalledFunction() : nullptr};
        constexpr unsigned kImmediateOperand{2};
        constexpr unsigned kWidthOperand{5};
        if (callee == nullptr || callee->getName() != "__builtin_rvtt_sfpxloadi" || call->arg_size() <= kWidthOperand) {
            return std::nullopt;
        }
        constexpr std::int64_t kUnsignedWord{-32};
        constexpr std::int64_t kSignedWord{31};
        const auto* const immediate{llvm::dyn_cast<llvm::ConstantInt>(call->getArgOperand(kImmediateOperand))};
        const auto* const width{llvm::dyn_cast<llvm::ConstantInt>(call->getArgOperand(kWidthOperand))};
        const bool fills_register{
            width != nullptr && (width->getSExtValue() == kUnsignedWord || width->getSExtValue() == kSignedWord)};
        return immediate != nullptr && fills_register
                   ? std::optional{static_cast<std::uint32_t>(immediate->getZExtValue())}
                   : std::nullopt;
    }
    return std::nullopt;
}

class FirstLocalRegister {
    InstructionWord content_;

public:
    [[nodiscard]] std::optional<std::uint32_t> Value() const { return content_.Field(0, ~0U); }

    void Forget() { content_ = {}; }

    void Execute(const InstructionWord word) {
        constexpr std::uint32_t kLowHalf{0xffff};
        constexpr std::uint32_t kLoadShortFloat{0x0};
        constexpr std::uint32_t kLoadUnsigned{0x2};
        constexpr std::uint32_t kLoadUpperHalf{0x8};
        constexpr std::uint32_t kLoadLowerHalf{0xa};
        constexpr std::uint32_t kLoadImmediate{0x71};
        constexpr std::uint32_t kConfigure{0x91};
        constexpr std::uint32_t kFirstSfpuOpcode{0x70};
        constexpr std::uint32_t kLastSfpuOpcode{0x99};
        constexpr std::uint32_t kReplay{0x04};
        constexpr std::uint32_t kMacroOperation{0x01};
        const auto opcode{word.Field(24, 0xff)};
        const bool is_other_unit{
            opcode && (*opcode < kFirstSfpuOpcode || *opcode > kLastSfpuOpcode) && *opcode != kReplay &&
            *opcode != kMacroOperation};
        if (is_other_unit || opcode == kConfigure) {
            return;
        }
        const auto destination{word.Field(20, 0xf)};
        if (opcode != kLoadImmediate || !destination) {
            Forget();
            return;
        }
        if (*destination != 0) {
            return;
        }
        const auto mode{word.Field(16, 0xf)};
        const InstructionWord half{word.known & kLowHalf, word.bits & kLowHalf};
        if (mode == kLoadUnsigned) {
            content_ = {~kLowHalf | half.known, half.bits};
        } else if (mode == kLoadShortFloat) {
            content_ = {kLowHalf | (half.known << 16U), half.bits << 16U};
        } else if (mode == kLoadLowerHalf) {
            content_ = {(content_.known & ~kLowHalf) | half.known, (content_.bits & ~kLowHalf) | half.bits};
        } else if (mode == kLoadUpperHalf) {
            content_ = {
                (content_.known & kLowHalf) | (half.known << 16U), (content_.bits & kLowHalf) | (half.bits << 16U)};
        } else {
            Forget();
        }
    }
};

class Collector {
    const llvm::DataLayout& layout_;
    WordReader words_;
    Architecture architecture_;
    FirstLocalRegister first_register_;
    ThreadAccesses result_;
    std::uint32_t next_recorded_{0};
    std::uint32_t left_to_record_{0};
    const Instruction* recording_{nullptr};
    bool is_executing_{false};
    std::vector<std::size_t> alternatives_;
    Instruction* current_{nullptr};

    [[nodiscard]] bool IsRecording() const { return left_to_record_ != 0; }

    void AddRecorded(StateAccess access) {
        result_.accesses.push_back(access);
        if (is_executing_) {
            access.recorded_slot.reset();
            result_.accesses.push_back(access);
        }
    }

    void Add(
        const Instruction& site,
        const HardwareEffect& effect,
        const std::optional<InstructionWord> template_word = std::nullopt,
        const bool is_certain = true) {
        const bool has_place{effect.address.has_value() && is_certain};
        if (!IsRecording()) {
            result_.accesses.push_back({&site, effect, has_place, std::nullopt, template_word});
            return;
        }
        if (effect.space == StateSpace::kReplay) {
            AddRecorded({&site, HardwareEffect{}, false, next_recorded_, template_word});
        } else {
            AddRecorded({&site, effect, has_place, next_recorded_, template_word});
        }
    }

    void AddUnresolved(const Instruction& site) { Add(site, HardwareEffect{}); }

    void StopRecording() {
        if (IsRecording()) {
            left_to_record_ = 0;
            AddUnresolved(*recording_);
        }
    }

    void StartRecording(
        const Instruction& site, const HardwareEffect& buffer, const std::optional<std::uint32_t> is_executing) {
        if (!buffer.address || !buffer.value || !is_executing) {
            AddUnresolved(site);
            return;
        }
        recording_ = &site;
        is_executing_ = *is_executing != 0;
        next_recorded_ = *buffer.address;
        left_to_record_ = *buffer.value == 0 ? kReplaySlots : *buffer.value;
    }

    [[nodiscard]] llvm::SmallVector<InstructionWord, 2> ChoicesOf(const Value& word, const Instruction& at) const {
        const auto* choice{llvm::dyn_cast<llvm::SelectInst>(&word)};
        InstructionWord common{~0U, 0};
        const auto* const filled{llvm::dyn_cast<llvm::BinaryOperator>(&word)};
        if (filled != nullptr && filled->getOpcode() == Instruction::Or) {
            for (const unsigned index : {0U, 1U}) {
                if (const auto* const selected{llvm::dyn_cast<llvm::SelectInst>(filled->getOperand(index))}) {
                    choice = selected;
                    common = words_.Read(*filled->getOperand(1 - index), at);
                }
            }
        }
        llvm::SmallVector<InstructionWord, 2> choices;
        if (choice != nullptr) {
            for (const auto* const candidate : {choice->getTrueValue(), choice->getFalseValue()}) {
                if (const auto* const constant{llvm::dyn_cast<llvm::ConstantInt>(candidate)}) {
                    const auto bits{static_cast<std::uint32_t>(constant->getZExtValue())};
                    choices.push_back({common.known | bits, (common.known & common.bits) | bits});
                }
            }
        }
        return choices;
    }

    [[nodiscard]] bool AddChoiceOfConfigurationWrites(const Instruction& site, const Value& word) {
        const auto choices{ChoicesOf(word, site)};
        if (IsRecording() || choices.size() != 2) {
            return false;
        }
        llvm::SmallVector<HardwareEffect, 4> effects;
        const bool is_decoded{llvm::all_of(choices, [&](const InstructionWord choice) {
            return AppendInstructionEffects(choice, architecture_, effects);
        })};
        const bool only_configures{llvm::all_of(effects, [](const HardwareEffect& effect) {
            return effect.space == StateSpace::kConfig && effect.access == AccessKind::kWrite;
        })};
        if (!is_decoded || effects.empty() || !only_configures) {
            return false;
        }
        for (auto& effect : effects) {
            effect.value.reset();
            Add(site, effect, std::nullopt, false);
        }
        first_register_.Execute({});
        return true;
    }

    void AddDestAccess(const std::optional<std::uint32_t> address) {
        constexpr std::uint32_t kRowsPerTile{64};
        const auto tiles{address.value_or(0) / kRowsPerTile};
        if (tiles != 0 && (!IsRecording() || is_executing_)) {
            result_.far_dest_accesses.push_back({current_, tiles});
        }
    }

    void AddIssuedWord(const Instruction& site, const Value& word) {
        if (!AddChoiceOfConfigurationWrites(site, word)) {
            AddWord(site, words_.ReadInstruction(word, site));
        }
    }

    void AddWord(const Instruction& site, const InstructionWord word) {
        constexpr auto kTouchesSfpu{
            [](const HardwareEffect& effect) { return effect.space == StateSpace::kSfpuConfig; }};
        const bool is_recorded{IsRecording()};
        llvm::SmallVector<HardwareEffect, 4> effects;
        static_cast<void>(AppendInstructionEffects(word, architecture_, effects));
        if (AccessesDestFromSfpu(word)) {
            AddDestAccess(word.Field(0, architecture_ == Architecture::kWormhole ? 0x3fff : 0x1fff));
        }
        if (!BelongsToSfpuCode(word, architecture_)) {
            result_.beyond_sfpu.push_back(&site);
        }
        for (auto& effect : effects) {
            constexpr std::uint32_t kFirstSequence{4};
            constexpr std::uint32_t kLastSequence{7};
            const auto address{effect.space == StateSpace::kSfpuConfig ? effect.address : std::nullopt};
            const bool sets_sequence{address >= kFirstSequence && address <= kLastSequence && word.Field(0, 1) == 0U};
            constexpr std::uint32_t kModifiers{0xf};
            const bool sets_constant{
                address >= kFirstProgrammableConstant && address <= kLastProgrammableConstant &&
                word.Field(0, kModifiers) == 0U};
            if (sets_sequence || sets_constant) {
                effect.value = first_register_.Value();
            }
        }
        const bool has_alternatives{
            llvm::count_if(effects, kTouchesSfpu) > 1 && IsTemplateWrite(effects.front()) &&
            effects.front().is_certain};
        for (const auto& effect : effects) {
            const auto first{result_.accesses.size()};
            Add(site, effect, std::nullopt, effect.is_certain);
            const bool is_alternative{has_alternatives && effect.space != StateSpace::kAddressMode};
            for (auto index{first}; is_alternative && index < result_.accesses.size(); ++index) {
                alternatives_.push_back(index);
            }
        }
        for (const auto& effect : effects) {
            if (effect.space == StateSpace::kReplay && effect.access == AccessKind::kWrite) {
                StartRecording(site, effect, word.Field(1, 1));
            }
        }
        if (!is_recorded) {
            first_register_.Execute(word);
        }
        if (is_recorded && IsRecording()) {
            ++next_recorded_;
            --left_to_record_;
        }
    }

    [[nodiscard]] bool MayDisableTemplateWrites() const {
        constexpr std::uint32_t kLaneConfiguration{15};
        constexpr std::uint32_t kDisableTemplateWrites{2};
        return llvm::any_of(result_.accesses, [&](const StateAccess& access) {
            const auto& [space, kind, address, mask, value, is_certain]{access.effect};
            return kind == AccessKind::kWrite &&
                   (space == StateSpace::kUnresolved ||
                    (space == StateSpace::kSfpuConfig && address.value_or(kLaneConfiguration) == kLaneConfiguration &&
                     (mask & kDisableTemplateWrites & value.value_or(~0U)) != 0));
        });
    }

    void ResolveAlternatives() {
        if (MayDisableTemplateWrites()) {
            for (const auto index : alternatives_) {
                result_.accesses[index].is_certain = false;
            }
            return;
        }
        std::set<const StateAccess*> impossible;
        for (const auto index : alternatives_) {
            const auto& access{result_.accesses[index]};
            if (access.effect.access != AccessKind::kWrite) {
                impossible.insert(&access);
            }
        }
        std::vector<StateAccess> possible;
        possible.reserve(result_.accesses.size() - impossible.size());
        for (const auto& access : result_.accesses) {
            if (!impossible.contains(&access)) {
                possible.push_back(access);
            }
        }
        result_.accesses = std::move(possible);
    }

    void AddReplay(const llvm::CallBase& call) {
        constexpr std::uint32_t kReplayOpcode{0x04};
        const auto field{[&](const unsigned index, const std::uint32_t mask, const unsigned shift) {
            const auto word{words_.Read(*call.getArgOperand(index), call)};
            return InstructionWord{(word.known & mask) << shift, (word.bits & mask) << shift};
        }};
        InstructionWord word{~((0x1fU << 14) | (0x3fU << 4) | 3U), kReplayOpcode << 24};
        for (const auto part : {field(4, 0x1f, 14), field(1, 0x3f, 4), field(5, 1, 1), field(6, 1, 0)}) {
            word.known |= part.known;
            word.bits |= part.bits;
        }
        AddWord(call, word);
    }

    void AddRegisterRead(const llvm::CallBase& call, const std::optional<std::uint32_t> index) {
        if (index.value_or(kFirstProgrammableConstant) >= kFirstProgrammableConstant) {
            Add(call, {StateSpace::kSfpuConfig, AccessKind::kRead, index, 0, std::nullopt});
        }
        if (index.value_or(0) < kDataRegisters && !KeepsRegister(call, index)) {
            Add(call, {StateSpace::kSfpuData, AccessKind::kRead, index, 0, std::nullopt});
        }
    }

    void AddRegisterWrite(const llvm::CallBase& call, const std::optional<std::uint32_t> index) {
        if (index.value_or(0) < kDataRegisters && !KeepsRegister(call, index)) {
            Add(call, {StateSpace::kSfpuData, AccessKind::kWrite, index, ~0U, std::nullopt});
        }
    }

    [[nodiscard]] bool MovesRegister(const llvm::CallBase& call, const std::uint32_t index) {
        const auto* const callee{call.getCalledFunction()};
        if (callee == nullptr || callee->isIntrinsic()) {
            return callee != nullptr && call.isLifetimeStartOrEnd();
        }
        const auto name{callee->getName()};
        return (name == "__builtin_rvtt_sfpreadlreg" || name == "__builtin_rvtt_sfpwritelreg") &&
               words_.Read(*call.getArgOperand(call.arg_size() - 1), call).Field(0, ~0U) == index;
    }

    [[nodiscard]] bool KeepsRegister(const llvm::CallBase& call, const std::optional<std::uint32_t> index) {
        llvm::SetVector<const llvm::Value*> copies;
        copies.insert(call.getArgOperand(0)->stripPointerCasts());
        for (std::size_t i{0}; index && i < copies.size(); ++i) {
            if (!llvm::isa<llvm::AllocaInst, llvm::LoadInst>(copies[i])) {
                return false;
            }
            for (const auto* const user : copies[i]->users()) {
                if (const auto* const load{llvm::dyn_cast<llvm::LoadInst>(user)}) {
                    copies.insert(load);
                } else if (const auto* const store{llvm::dyn_cast<llvm::StoreInst>(user)}) {
                    copies.insert(store->getValueOperand());
                    copies.insert(store->getPointerOperand());
                } else if (const auto* const other{llvm::dyn_cast<llvm::CallBase>(user)};
                           other == nullptr || !MovesRegister(*other, *index)) {
                    return false;
                }
            }
        }
        return index.has_value();
    }

    void AddBuiltin(const llvm::CallBase& call, const llvm::StringRef name) {
        const auto argument{[&](const unsigned index) {
            return index < call.arg_size() ? words_.Read(*call.getArgOperand(index), call).Field(0, ~0U) : std::nullopt;
        }};
        StopRecording();
        first_register_.Forget();
        if (name == "ttreplay") {
            AddReplay(call);
        } else if (name == "sfpreadlreg") {
            AddRegisterRead(call, argument(call.arg_size() - 1));
        } else if (name == "sfpwritelreg") {
            AddRegisterWrite(call, argument(call.arg_size() - 1));
        } else if (name.contains("config")) {
            constexpr unsigned kModifierOperand{1};
            const bool copies_vector{name == "sfpwriteconfig_v" && argument(kModifierOperand) == 0U};
            Add(call,
                {StateSpace::kSfpuConfig,
                 AccessKind::kWrite,
                 argument(call.arg_size() - 1),
                 ~0U,
                 copies_vector ? ImmediateIn(*call.getArgOperand(0)) : std::nullopt});
        } else if (name.starts_with("sfp") && call.hasStructRetAttr()) {
            Add(call, {StateSpace::kSfpuData, AccessKind::kWrite, std::nullopt, 0, std::nullopt});
            AddCompilerRecording(call);
        }
        if (name == "sfpload" || name == "sfpstore") {
            constexpr unsigned kAddressOperand{2};
            AddDestAccess(argument(kAddressOperand));
            AddAddressModeRead(call, argument(call.arg_size() - 1));
        }
    }

    void AddAddressModeRead(const llvm::CallBase& call, const std::optional<std::uint32_t> field) {
        const std::uint32_t first{architecture_ == Architecture::kWormhole ? 4U : 0U};
        Add(call,
            {StateSpace::kAddressMode, AccessKind::kRead, field ? std::optional{first + *field} : std::nullopt, 0},
            std::nullopt,
            field.has_value());
    }

    void AddCompilerRecording(const llvm::CallBase& call) {
        Add(call, {StateSpace::kReplay, AccessKind::kWrite, std::nullopt, 0, std::nullopt});
    }

    void AddStore(const Instruction& site, const Value& pointer, const Value* const stored, const bool is_volatile) {
        PointerTargets targets{layout_};
        targets.Add(&pointer, 0);
        if (is_volatile && targets.IsUntraced()) {
            result_.untraced_stores.push_back(&site);
        }
        const bool is_word{stored != nullptr && stored->getType()->isIntegerTy(kWordBits)};
        const auto add_instruction{[&] {
            if (is_word) {
                AddIssuedWord(site, *stored);
            } else {
                AddUnresolved(site);
            }
        }};
        if (targets.is_instruction_buffer) {
            add_instruction();
        }
        std::set<std::pair<StateSpace, std::optional<std::uint32_t>>> places;
        for (const auto address : targets.addresses) {
            const auto region{address & kRegionMask};
            const auto index{(address - region) / 4};
            const auto place{[&](const std::uint32_t word) {
                return targets.is_exact && is_word ? std::optional{word} : std::nullopt;
            }};
            if (region == kInstructionBuffer && !targets.is_instruction_buffer) {
                add_instruction();
            } else if (region == kConfigBase) {
                places.emplace(StateSpace::kConfig, place(index % ConfigurationBankWords(architecture_)));
            } else if (region == kMacroOperationBase) {
                places.emplace(StateSpace::kMacroOperation, place(index));
            }
        }
        const auto word{is_word ? words_.Read(*stored, site) : InstructionWord{}};
        for (const auto& [space, address] : places) {
            Add(site,
                {space, AccessKind::kWrite, address, ~0U, word.Field(0, ~0U)},
                space == StateSpace::kMacroOperation ? std::optional{word} : std::nullopt);
        }
    }

    void AddAssembly(const llvm::CallBase& call, const llvm::InlineAsm& assembly) {
        switch (Classify(call, assembly)) {
            case AssemblyKind::kInstructionWord: AddIssuedWord(call, *call.getArgOperand(0)); return;
            case AssemblyKind::kStore: AddStore(call, *call.getArgOperand(0), call.getArgOperand(1), true); return;
            case AssemblyKind::kHarmless: return;
            case AssemblyKind::kUnknown:
                first_register_.Forget();
                result_.unknown_assembly.push_back(&call);
                return;
        }
    }

    void AddCall(const llvm::CallBase& call) {
        if (const auto* const assembly{llvm::dyn_cast<llvm::InlineAsm>(call.getCalledOperand())}) {
            AddAssembly(call, *assembly);
        } else if (const auto* const memory{llvm::dyn_cast<llvm::MemIntrinsic>(&call)}) {
            AddStore(call, *memory->getRawDest(), nullptr, memory->isVolatile());
        } else if (const auto* const callee{call.getCalledFunction()}) {
            auto name{callee->getName()};
            if (name.consume_front(kBuiltinPrefix)) {
                AddBuiltin(call, name);
            } else if (!callee->isIntrinsic()) {
                first_register_.Forget();
            }
        } else {
            first_register_.Forget();
        }
    }

public:
    Collector(llvm::Function& function, const Architecture architecture) :
        layout_(function.getParent()->getDataLayout()), words_(function), architecture_(architecture) {}

    ThreadAccesses Run(llvm::Function& function) {
        const llvm::ReversePostOrderTraversal<const llvm::Function*> order{&function};
        const llvm::SmallPtrSet<const llvm::BasicBlock*, 32> reachable{order.begin(), order.end()};
        for (auto& block : function) {
            if (!reachable.contains(&block)) {
                continue;
            }
            first_register_.Forget();
            for (auto& instruction : block) {
                current_ = &instruction;
                if (const auto* const store{llvm::dyn_cast<llvm::StoreInst>(&instruction)}) {
                    AddStore(instruction, *store->getPointerOperand(), store->getValueOperand(), store->isVolatile());
                } else if (const auto* const update{llvm::dyn_cast<llvm::AtomicRMWInst>(&instruction)}) {
                    AddStore(instruction, *update->getPointerOperand(), nullptr, true);
                } else if (const auto* const exchange{llvm::dyn_cast<llvm::AtomicCmpXchgInst>(&instruction)}) {
                    AddStore(instruction, *exchange->getPointerOperand(), nullptr, true);
                } else if (const auto* const call{llvm::dyn_cast<llvm::CallBase>(&instruction)}) {
                    AddCall(*call);
                }
            }
            StopRecording();
        }
        ResolveAlternatives();
        return std::move(result_);
    }
};

}  // namespace

ThreadAccesses CollectAccesses(llvm::Function& function, const Architecture architecture) {
    return Collector{function, architecture}.Run(function);
}

}  // namespace tt::lint::contract
