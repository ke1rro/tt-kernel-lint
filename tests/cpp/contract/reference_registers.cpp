#include "reference_registers.hpp"

#include <algorithm>

#include "llvm/IR/Constants.h"

namespace tt::lint::reference {
namespace {

constexpr std::uint32_t kFirstSharedConstant{12};

enum class Opcode : std::uint32_t {
    kReplay = 0x04,
    kStore = 0x72,
    kMove = 0x7c,
    kMultiplyAdd = 0x84,
    kAdd = 0x85,
    kMultiply = 0x86,
    kConfigure = 0x91
};

constexpr std::uint32_t Bits(const std::uint32_t word, const unsigned shift, const unsigned width) {
    return (word >> shift) & ((1U << width) - 1);
}

constexpr Opcode OpcodeOf(const std::uint32_t word) { return static_cast<Opcode>(Bits(word, 24, 8)); }

constexpr std::optional<unsigned> SharedConstant(const unsigned local_register) {
    const bool is_shared{
        local_register >= kFirstSharedConstant && local_register < kFirstSharedConstant + kSharedConstantCount};
    return is_shared ? std::optional{local_register - kFirstSharedConstant} : std::nullopt;
}

bool Declares(const std::uint32_t mask, const unsigned index) { return ((RegistersOfMask(mask) >> index) & 1U) != 0; }

struct ReplayWord {
    bool is_recording;
    bool is_executing;
    unsigned length;
    unsigned first;

    explicit constexpr ReplayWord(const std::uint32_t word) :
        is_recording(Bits(word, 0, 1) != 0),
        is_executing(Bits(word, 1, 1) != 0),
        length(Bits(word, 4, 10)),
        first(Bits(word, 14, 10) % kReplaySlotCount) {}
};

bool IsContractMember(const llvm::DILocation& location) {
    const auto name{location.getScope()->getSubprogram()->getName()};
    return name.starts_with("Contract") || name.starts_with("~Contract");
}

const llvm::DILocation* CallOfContractMember(const llvm::Instruction& marker) {
    const llvm::DILocation* location{marker.getDebugLoc()};
    while (location != nullptr && !IsContractMember(*location)) {
        location = location->getInlinedAt();
    }
    while (location != nullptr && IsContractMember(*location)) {
        location = location->getInlinedAt();
    }
    return location;
}

std::uint32_t ConstantArgument(const llvm::CallBase& call, const unsigned index) {
    const auto* const number{llvm::dyn_cast<llvm::ConstantInt>(call.getArgOperand(index))};
    return number != nullptr ? static_cast<std::uint32_t>(number->getZExtValue()) : 0;
}

}  // namespace

unsigned ContractFrames::Number(const Key key) {
    const auto [position, inserted]{numbers_.try_emplace(key, static_cast<unsigned>(frames_.size()))};
    if (inserted) {
        frames_.emplace_back();
    }
    return position->second;
}

void ContractFrames::Add(const llvm::CallBase& marker, const EventKind kind) {
    const auto* const place{CallOfContractMember(marker)};
    if (place == nullptr) {
        return;
    }
    auto& frame{frames_[Number({place->getScope()->getSubprogram(), place->getInlinedAt()})]};
    if (kind == EventKind::kContractPush) {
        frame.is_covering = true;
    } else if (kind == EventKind::kUseRegisters || kind == EventKind::kLoadRegisters) {
        frame.is_stated = true;
        (kind == EventKind::kUseRegisters ? frame.declared_uses : frame.declared_loads) = ConstantArgument(marker, 0);
        frame.owner = ConstantArgument(marker, 1);
    }
}

std::optional<unsigned> ContractFrames::FrameOfMarker(const llvm::Instruction& marker) const {
    const auto* const place{CallOfContractMember(marker)};
    if (place == nullptr) {
        return std::nullopt;
    }
    const auto found{numbers_.find({place->getScope()->getSubprogram(), place->getInlinedAt()})};
    return found != numbers_.end() ? std::optional{found->second} : std::nullopt;
}

llvm::SmallVector<unsigned, 2> ContractFrames::Around(const llvm::Instruction& instruction) const {
    llvm::SmallVector<unsigned, 2> result;
    for (const llvm::DILocation* place{instruction.getDebugLoc()}; place != nullptr; place = place->getInlinedAt()) {
        const auto found{numbers_.find({place->getScope()->getSubprogram(), place->getInlinedAt()})};
        if (found != numbers_.end() && frames_[found->second].is_stated) {
            result.push_back(found->second);
        }
    }
    return result;
}

void RegisterMachine::Reset() {
    recorded_.fill({});
    next_slot_ = 0;
    left_to_record_ = 0;
    is_executing_ = true;
    recorder_ = nullptr;
}

bool RegisterMachine::Read(
    const unsigned index, const ContractFrame* const contract, std::vector<Obligation>& violated) const {
    if (contract == nullptr) {
        return true;
    }
    if (!state_.IsOwnedBy(index, contract->owner)) {
        violated.push_back({Rule::kOwner, 0, index});
    }
    return Declares(contract->declared_uses, index);
}

bool RegisterMachine::Write(const unsigned index, const ContractFrame* const contract) {
    state_.Load(index, contract != nullptr ? std::optional{contract->owner} : std::nullopt);
    return contract == nullptr || Declares(contract->declared_loads, index);
}

bool RegisterMachine::Replay(
    const std::uint32_t word, const ContractFrame* const contract, std::vector<Obligation>& violated) {
    const ReplayWord replay{word};
    bool is_declared{true};
    for (unsigned slot{replay.first}; slot < std::min(replay.first + replay.length, kReplaySlotCount); ++slot) {
        const unsigned index{kSharedConstantCount + slot};
        const auto& recorded{recorded_[slot]};
        const auto owner{state_.OwnerOf(index)};
        const bool is_known{owner == recorded.owner && (contract == nullptr || owner == contract->owner)};
        is_declared &= Read(index, contract, violated);
        if (is_known && OpcodeOf(recorded.word) != Opcode::kReplay) {
            is_declared &= Execute(recorded.word, contract, violated);
        }
    }
    return is_declared;
}

bool RegisterMachine::Execute(
    const std::uint32_t word, const ContractFrame* const contract, std::vector<Obligation>& violated) {
    const auto read{[&](const unsigned shift) {
        const auto index{SharedConstant(Bits(word, shift, 4))};
        return !index || Read(*index, contract, violated);
    }};
    switch (OpcodeOf(word)) {
        case Opcode::kConfigure: {
            const auto index{SharedConstant(Bits(word, 4, 4))};
            return !index || Write(*index, contract);
        }
        case Opcode::kStore: return read(20);
        case Opcode::kMove: return read(8);
        case Opcode::kMultiplyAdd:
        case Opcode::kAdd:
        case Opcode::kMultiply: {
            const bool first{read(16)};
            const bool second{read(12)};
            return read(8) && first && second;
        }
        case Opcode::kReplay: return Replay(word, contract, violated);
        default: return true;
    }
}

bool RegisterMachine::Issue(
    const std::uint32_t word, const ContractFrame* const contract, std::vector<Obligation>& violated) {
    if (IsRecording()) {
        if (contract != recorder_) {
            return false;
        }
        recorded_[next_slot_] = {word, contract != nullptr ? std::optional{contract->owner} : std::nullopt};
        const bool is_declared{Write(kSharedConstantCount + next_slot_, contract)};
        next_slot_ = (next_slot_ + 1) % kReplaySlotCount;
        --left_to_record_;
        return is_declared && (!is_executing_ || Execute(word, contract, violated));
    }
    if (const ReplayWord replay{word}; OpcodeOf(word) == Opcode::kReplay && replay.is_recording) {
        next_slot_ = replay.first;
        left_to_record_ = replay.length;
        is_executing_ = replay.is_executing;
        recorder_ = contract;
        return true;
    }
    return Execute(word, contract, violated);
}

}  // namespace tt::lint::reference
