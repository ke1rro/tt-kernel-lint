#include "reference_registers.hpp"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"

namespace tt::lint::reference {
namespace {

constexpr unsigned kBackdoor{12};
constexpr unsigned kSequences{4};
constexpr unsigned kMacroOptions{8};
constexpr unsigned kLaneConfiguration{15};
constexpr unsigned kImmediateFlag{1};

constexpr unsigned kUpperAddressModes{4};
constexpr std::uint32_t kNothingWord{0x02000000};

enum class Opcode : std::uint32_t {
    kMacroOperation = 0x01,
    kNothing = 0x02,
    kMacroOperationMask = 0x03,
    kReplay = 0x04,
    kLoad = 0x70,
    kLoadImmediate = 0x71,
    kStore = 0x72,
    kMove = 0x7c,
    kMultiplyAdd = 0x84,
    kAdd = 0x85,
    kMultiply = 0x86,
    kConfigure = 0x91,
    kLoadMacro = 0x93
};

constexpr std::uint32_t Bits(const std::uint32_t word, const unsigned shift, const unsigned width) {
    return (word >> shift) & ((1U << width) - 1);
}

constexpr Opcode OpcodeOf(const std::uint32_t word) { return static_cast<Opcode>(Bits(word, 24, 8)); }

constexpr bool IsNop(const std::uint32_t word) { return OpcodeOf(word) == Opcode::kNothing; }

constexpr bool IsConstant(const unsigned index) {
    return index >= kFirstConstant && index < kFirstConstant + kConstantCount;
}

std::optional<std::uint32_t> AfterLoadImmediate(const std::optional<std::uint32_t> held, const std::uint32_t word) {
    constexpr unsigned kShortFloat{0};
    constexpr unsigned kUnsignedHalf{2};
    constexpr unsigned kUpperHalf{8};
    constexpr unsigned kLowerHalf{10};
    if (Bits(word, 20, 4) != 0) {
        return held;
    }
    const std::uint32_t immediate{Bits(word, 0, 16)};
    switch (Bits(word, 16, 4)) {
        case kShortFloat: return immediate << 16U;
        case kUnsignedHalf: return immediate;
        case kUpperHalf: return held ? std::optional{(immediate << 16U) | (*held & 0xffffU)} : std::nullopt;
        case kLowerHalf: return held ? std::optional{(*held & 0xffff0000U) | immediate} : std::nullopt;
        default: return std::nullopt;
    }
}

std::optional<std::uint32_t> ConfiguredConstant(
    const std::uint32_t word, const std::optional<std::uint32_t> first_local) {
    constexpr std::array<std::uint32_t, kConstantCount> kDefaults{0xbf800000, 0x3b000000, 0xbf2cc4c7, 0xbeb08ff9};
    switch (Bits(word, 0, 4)) {
        case 0: return first_local;
        case kImmediateFlag: return kDefaults.at(Bits(word, 4, 4) - kFirstConstant);
        default: return std::nullopt;
    }
}

constexpr bool IsShared(const unsigned index) {
    return index < kLaneConfiguration ? index <= kMacroOptions || index >= kFirstConstant : index >= kSfpuRegisterCount;
}

struct ReplayWord {
    bool is_recording;
    bool is_executing;
    unsigned length;
    unsigned first;

    explicit constexpr ReplayWord(const std::uint32_t word) :
        is_recording(Bits(word, 0, 1) != 0),
        is_executing(Bits(word, 1, 1) != 0),
        length(Bits(word, 4, 6)),
        first(Bits(word, 14, 5)) {}

    [[nodiscard]] constexpr bool IsDefined() const { return length != 0 && first + length <= kReplaySlotCount; }
};

using Expansion = llvm::SmallVector<unsigned, 32>;

Expansion ExpandMasked(const std::uint32_t word, const std::uint32_t skipped, const std::uint32_t flags) {
    constexpr unsigned kExtra{2};
    constexpr unsigned kFirst{3};
    constexpr unsigned kSkip{7};
    constexpr unsigned kSkipExtra{8};
    Expansion result;
    std::uint32_t mask{(skipped << 16U) | Bits(word, 0, 16)};
    for (unsigned left{Bits(word, 16, 7) + 1}; left > 0; --left, mask >>= 1U) {
        const bool is_skipped{(mask & 1U) != 0};
        result.push_back(is_skipped ? kSkip : kFirst);
        if (!is_skipped && (flags & 2U) != 0) {
            result.append({kFirst + 1, kFirst + 2, kFirst + 3});
        }
        if ((flags & 1U) != 0) {
            result.push_back(is_skipped ? kSkipExtra : kExtra);
        }
    }
    return result;
}

template <class IsIdle>
Expansion ExpandLoops(const unsigned outer, const unsigned inner, const IsIdle& is_idle) {
    constexpr unsigned kStart{2};
    constexpr unsigned kEnd{3};
    constexpr unsigned kBody{5};
    constexpr unsigned kLast{7};
    constexpr unsigned kLastOfOthers{8};
    const bool alternates{!is_idle(kBody + 1)};
    const unsigned steps{alternates ? inner * 2 : inner};
    Expansion result;
    unsigned emitted{0};
    for (unsigned round{0}; round < outer; ++round) {
        if (!is_idle(kStart)) {
            result.push_back(kStart);
        }
        for (unsigned step{0}; step < steps; ++step, ++emitted) {
            const unsigned last{round + 1 == outer ? kLast : kLastOfOthers};
            result.push_back(step + 1 == steps ? last : kBody + (alternates ? emitted % 2 : 0));
        }
        if (!is_idle(kEnd)) {
            result.push_back(kEnd);
            if (!is_idle(kEnd + 1)) {
                result.push_back(kEnd + 1);
            }
        }
    }
    return result;
}

}  // namespace

std::optional<unsigned> AddressModeAt(const std::uint32_t address) {
    constexpr std::uint32_t kFirstDstSection{23};
    const bool is_mode{address >= kFirstDstSection && address < kFirstDstSection + kAddressModeCount};
    return is_mode ? std::optional{address - kFirstDstSection} : std::nullopt;
}

std::uint32_t AddressModeContent(const std::uint32_t value) {
    constexpr unsigned kDstBits{13};
    return Bits(value, 0, kDstBits);
}

bool LoadPlan::Loads(const Operation operation, const unsigned mode, const std::uint32_t content) const {
    const auto position{loads_.find(operation)};
    return position != loads_.end() && position->second.contents.at(mode).contains(content);
}

bool LoadPlan::LoadsAny(const Operation operation, const unsigned mode) const {
    const auto position{loads_.find(operation)};
    return position != loads_.end() && !position->second.contents.at(mode).empty();
}

void LoadPlan::AddUnknownCall(const Operation operation) {
    has_unknown_calls_ |= !operation;
    loads_[operation].has_unknown_calls = true;
}

bool LoadPlan::HasUnknownWords(const Operation operation) const {
    const auto position{loads_.find(operation)};
    return position != loads_.end() && position->second.has_unknown_words;
}

bool LoadPlan::HasUnknownCalls(const Operation operation) const {
    const auto position{loads_.find(operation)};
    return has_unknown_calls_ || (position != loads_.end() && position->second.has_unknown_calls);
}

bool LoadPlan::MayLoadOnly(const Operation operation, const unsigned index, const std::uint32_t content) const {
    const auto position{loads_.find(operation)};
    if (position == loads_.end() || HasUnknownCalls(operation)) {
        return false;
    }
    const auto& loads{position->second};
    const auto& contents{loads.constants.at(index - kFirstConstant)};
    const bool may_load_more{loads.has_unknown_words || loads.has_unknown_templates};
    return contents.empty() ? may_load_more : contents.size() == 1 && *contents.begin() == content;
}

void ConstantLoads::Issue(const std::uint32_t word, const LoadPlan::Operation operation, LoadPlan& plan) {
    constexpr std::uint32_t kFirstVectorOpcode{0x70};
    constexpr std::uint32_t kLastVectorOpcode{0x99};
    const auto opcode{OpcodeOf(word)};
    const unsigned target{Bits(word, 4, 4)};
    if (opcode == Opcode::kConfigure && IsConstant(target)) {
        plan.AddConstant(
            operation, target, left_to_record_ != 0 ? std::nullopt : ConfiguredConstant(word, first_local_));
    }
    if (left_to_record_ != 0) {
        --left_to_record_;
        return;
    }
    const auto number{static_cast<std::uint32_t>(opcode)};
    const bool is_vector_word{number >= kFirstVectorOpcode && number <= kLastVectorOpcode};
    if (opcode == Opcode::kLoadImmediate) {
        first_local_ = AfterLoadImmediate(first_local_, word);
    } else if (opcode == Opcode::kReplay || opcode == Opcode::kMacroOperation) {
        Forget();
        const ReplayWord replay{word};
        left_to_record_ = opcode == Opcode::kReplay && replay.is_recording ? replay.length : 0;
    } else if (is_vector_word && opcode != Opcode::kConfigure) {
        Forget();
    }
}

void ConstantLoads::StoreTemplate(const std::uint32_t word, const LoadPlan::Operation operation, LoadPlan& plan) {
    if (OpcodeOf(word) == Opcode::kConfigure && IsConstant(Bits(word, 4, 4))) {
        plan.AddConstant(operation, Bits(word, 4, 4), std::nullopt);
    }
}

RegisterMachine::Loader RegisterMachine::LoaderOf(const Operation operation) {
    return operation ? Loader{Origin::kOperation, *operation} : Loader{Origin::kUnreported, 0};
}

void RegisterMachine::Reset() { *this = RegisterMachine{tracks_data_registers_, *plan_}; }

void RegisterMachine::Read(const unsigned index, const Operation operation, RegisterFindings& found) const {
    if (!operation || !IsShared(index) || (index >= kFirstDataRegister && !tracks_data_registers_)) {
        return;
    }
    const auto& loader{loaders_[index]};
    const bool has_reset_value{index == kFirstConstant && loader.origin == Origin::kReset};
    if (has_reset_value || loader == LoaderOf(operation)) {
        return;
    }
    const auto content{IsConstant(index) ? constants_.at(index - kFirstConstant) : std::nullopt};
    const bool may_be_right{content && plan_->MayLoadOnly(operation, index, *content)};
    (may_be_right ? found.unjudged : found.violated).push_back({Rule::kOwner, 0, index});
}

bool RegisterMachine::IsForeign(const unsigned index, const Operation operation) const {
    return operation && loaders_[index] != LoaderOf(operation);
}

void RegisterMachine::Write(const unsigned index, const Operation operation) {
    loaders_[index] = LoaderOf(operation);
    if (IsConstant(index)) {
        constants_.at(index - kFirstConstant).reset();
    }
}

void RegisterMachine::ReadLocal(const unsigned local, const Operation operation, RegisterFindings& found) const {
    if (local < kDataRegisterCount) {
        Read(kFirstDataRegister + local, operation, found);
    } else if (local >= kFirstConstant) {
        Read(local, operation, found);
    }
}

void RegisterMachine::WriteLocal(const unsigned local, const Operation operation) {
    if (local < kDataRegisterCount) {
        Write(kFirstDataRegister + local, operation);
    }
}

bool RegisterMachine::ReplaySlots(const std::uint32_t word, const Operation operation, RegisterFindings& found) {
    const ReplayWord replay{word};
    for (unsigned slot{replay.first}; slot < replay.first + replay.length; ++slot) {
        const unsigned index{kSfpuRegisterCount + slot};
        Read(index, operation, found);
        if (IsForeign(index, operation)) {
            continue;
        }
        if (!recorded_[slot] || !ExecuteOnSfpu(*recorded_[slot], operation, found)) {
            return false;
        }
    }
    return true;
}

void RegisterMachine::UseAddressMode(const unsigned mode, const Operation operation, RegisterFindings& found) const {
    constexpr unsigned kResting{7};
    const auto& content{address_modes_.at(mode)};
    const bool rests{mode == kResting && content == 0U};
    const bool is_own_unknown{operation && unknown_loaders_.at(mode) == LoaderOf(operation)};
    if (rests || is_own_unknown || (content && plan_->Loads(operation, mode, *content))) {
        return;
    }
    const Obligation obligation{Rule::kAddressMode, 0, mode};
    const bool has_unknown_loads{
        plan_->HasUnknownCalls(operation) || (mode != kResting && !plan_->LoadsAny(operation, mode))};
    if (content && plan_->HasUnknownWords(operation)) {
        found.unjudged.push_back(obligation);
    } else if (content && has_unknown_loads) {
        found.undecided.push_back(obligation);
    } else {
        found.violated.push_back(obligation);
    }
}

void RegisterMachine::LoadFromDst(const unsigned field, const Operation operation, RegisterFindings& found) const {
    UseAddressMode(kUpperAddressModes + field, operation, found);
}

void RegisterMachine::WriteThreadConfiguration(const std::uint32_t address, const std::uint32_t value) {
    if (const auto mode{AddressModeAt(address)}) {
        address_modes_.at(*mode) = AddressModeContent(value);
        unknown_loaders_.at(*mode).reset();
    }
}

void RegisterMachine::Configure(const std::uint32_t word, const Operation operation) {
    const unsigned target{Bits(word, 4, 4)};
    const bool is_immediate{target >= kSequences && (word & kImmediateFlag) != 0};
    Write(target, operation);
    if (IsConstant(target)) {
        constants_.at(target - kFirstConstant) = ConfiguredConstant(word, first_local_);
    }
    if (target >= kSequences && target < kMacroOptions) {
        sequences_.at(target - kSequences) = is_immediate ? std::optional{Bits(word, 8, 16)} : first_local_;
    }
}

bool RegisterMachine::RunSequence(const unsigned sequence, const Operation operation, RegisterFindings& found) {
    constexpr unsigned kUnits{4};
    constexpr unsigned kStoreUnit{3};
    constexpr unsigned kUndefined{1};
    constexpr unsigned kFirstSelector{4};
    Read(kSequences + sequence, operation, found);
    if (IsForeign(kSequences + sequence, operation)) {
        return true;
    }
    const auto steps{sequences_.at(sequence)};
    for (unsigned unit{0}; unit < kUnits && steps; ++unit) {
        const std::uint32_t step{*steps >> (8U * unit)};
        const unsigned selector{Bits(step, 0, 3)};
        if (selector == kUndefined) {
            return false;
        }
        if (selector >= kFirstSelector) {
            Read(selector - kFirstSelector, operation, found);
        }
        if (selector != 0 && (unit == kStoreUnit || Bits(step, 3, 3) != 0)) {
            Read(kMacroOptions, operation, found);
        }
    }
    return true;
}

bool RegisterMachine::ExecuteOnSfpu(const std::uint32_t word, const Operation operation, RegisterFindings& found) {
    const unsigned loaded{Bits(word, 20, 4)};
    const unsigned computed{Bits(word, 4, 4)};
    const unsigned modifiers{Bits(word, 0, 4)};
    const unsigned address_mode{kUpperAddressModes + Bits(word, 14, 2)};
    const auto read{[&](const unsigned local) { ReadLocal(local, operation, found); }};
    const auto becomes_template{[&](const unsigned local) {
        if (local >= kBackdoor) {
            Write(local - kBackdoor, operation);
        }
        return local >= kBackdoor;
    }};
    const auto compute{[&] {
        if (computed == 0) {
            first_local_.reset();
        }
        WriteLocal(computed, operation);
    }};
    switch (OpcodeOf(word)) {
        case Opcode::kNothing: return true;
        case Opcode::kConfigure:
            if (!IsShared(computed)) {
                return false;
            }
            if (computed < kSequences || (modifiers & kImmediateFlag) == 0) {
                read(0);
            }
            Configure(word, operation);
            return true;
        case Opcode::kLoad:
        case Opcode::kLoadImmediate: {
            const bool is_immediate{OpcodeOf(word) == Opcode::kLoadImmediate};
            if (!is_immediate) {
                UseAddressMode(address_mode, operation, found);
            }
            if (becomes_template(loaded)) {
                return true;
            }
            if (is_immediate) {
                first_local_ = AfterLoadImmediate(first_local_, word);
            } else if (loaded == 0) {
                first_local_.reset();
            }
            WriteLocal(loaded, operation);
            return true;
        }
        case Opcode::kStore:
            UseAddressMode(address_mode, operation, found);
            if (!becomes_template(loaded)) {
                read(loaded);
            }
            return true;
        case Opcode::kMove: {
            constexpr unsigned kFromConfiguration{8};
            const unsigned source{Bits(word, 8, 4)};
            if (becomes_template(computed)) {
                return true;
            }
            if ((modifiers & kFromConfiguration) == 0) {
                read(source);
            } else if (source < kFirstConstant) {
                Read(source, operation, found);
            }
            compute();
            return true;
        }
        case Opcode::kMultiplyAdd:
        case Opcode::kAdd:
        case Opcode::kMultiply:
            if (becomes_template(computed)) {
                return true;
            }
            if (modifiers != 0) {
                return false;
            }
            for (const unsigned shift : {16U, 12U, 8U}) {
                read(Bits(word, shift, 4));
            }
            compute();
            return true;
        case Opcode::kLoadMacro: {
            const unsigned target{Bits(word, 20, 2) | (Bits(word, 0, 1) << 2U)};
            first_local_.reset();
            UseAddressMode(address_mode, operation, found);
            if (!RunSequence(Bits(word, 22, 2), operation, found)) {
                return false;
            }
            WriteLocal(target, operation);
            return true;
        }
        default: return false;
    }
}

bool RegisterMachine::Emit(const std::uint32_t word, const Operation operation, RegisterFindings& found) {
    const ReplayWord replay{word};
    const bool is_replay{OpcodeOf(word) == Opcode::kReplay};
    if (is_replay && (IsRecording() || !replay.IsDefined())) {
        return false;
    }
    if (IsRecording()) {
        Write(kSfpuRegisterCount + next_slot_, operation);
        recorded_[next_slot_] = word;
        ++next_slot_;
        --left_to_record_;
        return !is_executing_ || ExecuteOnSfpu(word, operation, found);
    }
    if (is_replay && replay.is_recording) {
        next_slot_ = replay.first;
        left_to_record_ = replay.length;
        is_executing_ = replay.is_executing;
        return true;
    }
    return is_replay ? ReplaySlots(word, operation, found) : ExecuteOnSfpu(word, operation, found);
}

bool RegisterMachine::ExpandMacroOperation(
    const std::uint32_t word, const Operation operation, RegisterFindings& found) {
    constexpr unsigned kCountBits{7};
    const auto is_usable{[&](const std::optional<Word>& entry) {
        return entry && (!operation || entry->loader == LoaderOf(operation));
    }};
    if (IsRecording() || !llvm::all_of(templates_, is_usable)) {
        return false;
    }
    const auto is_idle{[&](const unsigned index) { return IsNop(templates_[index]->bits); }};
    Expansion expansion;
    if (Bits(word, 23, 1) == 0) {
        expansion = ExpandMasked(word, skip_mask_, templates_[1]->bits);
    } else {
        const unsigned outer{Bits(templates_[0]->bits, 0, kCountBits)};
        const unsigned inner{Bits(templates_[1]->bits, 0, kCountBits)};
        constexpr std::array<unsigned, 2> kEnds{3, 4};
        if (inner == 0 && outer != 0 && is_idle(2) && !llvm::all_of(kEnds, is_idle)) {
            return false;
        }
        expansion = ExpandLoops(outer, inner, is_idle);
    }
    return llvm::all_of(
        expansion, [&](const unsigned index) { return Emit(templates_[index]->bits, operation, found); });
}

bool RegisterMachine::Issue(const std::uint32_t word, const Operation operation, RegisterFindings& found) {
    switch (OpcodeOf(word)) {
        case Opcode::kMacroOperation: return ExpandMacroOperation(word, operation, found);
        case Opcode::kMacroOperationMask: skip_mask_ = Bits(word, 0, 16); return true;
        default: return Emit(word, operation, found);
    }
}

bool RegisterMachine::StoreTemplate(const unsigned index, const std::uint32_t word, const Operation operation) {
    if (index >= kTemplateWordCount) {
        return false;
    }
    templates_[index] = Word{word, LoaderOf(operation)};
    return true;
}

void RegisterMachine::RunCompiledCode(const Operation operation, Choices& choices) {
    constexpr unsigned kEffects{3};
    const auto effect{choices.Pick(kEffects)};
    std::uint64_t seed{effect == 2 ? choices.Value(64) : 0};
    for (unsigned index{kSfpuRegisterCount}; index < kRegisterCount && effect != 0; ++index) {
        if (effect == 2 && NextRandom(seed) % 2 == 0) {
            continue;
        }
        Write(index, operation);
        if (index < kFirstDataRegister) {
            recorded_[index - kSfpuRegisterCount] = kNothingWord;
        }
    }
    first_local_.reset();
}

void RegisterMachine::Havoc(
    const Operation operation, const std::uint32_t operation_count, Choices& choices, RegisterFindings& found) {
    if (choices.Pick(2) != 0) {
        for (unsigned index{0}; index < kRegisterCount; ++index) {
            Read(index, operation, found);
        }
        for (unsigned mode{kUpperAddressModes}; mode < kAddressModeCount && operation; ++mode) {
            UseAddressMode(mode, operation, found);
        }
    }
    constexpr unsigned kEffects{3};
    const auto effect{choices.Pick(kEffects)};
    std::uint64_t seed{effect == 2 ? choices.Value(64) : 0};
    const unsigned count{tracks_data_registers_ ? kRegisterCount : kFirstDataRegister};
    for (unsigned index{0}; index < count && effect != 0; ++index) {
        const auto random{NextRandom(seed)};
        const Operation other{
            operation_count != 0 ? Operation{static_cast<std::uint32_t>((random >> 32U) % operation_count)}
                                 : std::nullopt};
        if (effect == 1 || random % 4 == 0) {
            Write(index, operation);
        } else if (random % 4 == 1) {
            Write(index, operation ? operation : other);
        } else {
            continue;
        }
        if (index >= kSfpuRegisterCount && index < kFirstDataRegister) {
            recorded_[index - kSfpuRegisterCount] = kNothingWord;
        }
    }
    for (unsigned mode{0}; mode < kAddressModeCount; ++mode) {
        if (effect != 0 && NextRandom(seed) % 2 == 0) {
            address_modes_.at(mode) = static_cast<std::uint32_t>(NextRandom(seed) % 3);
            unknown_loaders_.at(mode) = LoaderOf(operation);
        }
    }
    templates_.fill(std::nullopt);
    sequences_.fill(std::nullopt);
    first_local_.reset();
}

}  // namespace tt::lint::reference
