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
        if (found != numbers_.end()) {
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
    recorder_.reset();
}

void RegisterMachine::Read(
    const unsigned local_register,
    const std::optional<std::uint32_t> owner,
    std::vector<Obligation>& violated) const {
    if (!owner || local_register < kFirstSharedConstant ||
        local_register >= kFirstSharedConstant + kSharedConstantCount) {
        return;
    }
    if (const unsigned index{local_register - kFirstSharedConstant}; !state_.IsOwnedBy(index, *owner)) {
        violated.push_back({Rule::kOwner, 0, index});
    }
}

void RegisterMachine::Execute(
    const std::uint32_t word, const std::optional<std::uint32_t> owner, std::vector<Obligation>& violated) {
    switch (static_cast<Opcode>(Bits(word, 24, 8))) {
        case Opcode::kConfigure: {
            const unsigned target{Bits(word, 4, 4)};
            if (target >= kFirstSharedConstant && target < kFirstSharedConstant + kSharedConstantCount) {
                state_.Load(target - kFirstSharedConstant, owner);
            }
            return;
        }
        case Opcode::kStore: Read(Bits(word, 20, 4), owner, violated); return;
        case Opcode::kMove: Read(Bits(word, 8, 4), owner, violated); return;
        case Opcode::kMultiplyAdd:
        case Opcode::kAdd:
        case Opcode::kMultiply:
            Read(Bits(word, 16, 4), owner, violated);
            Read(Bits(word, 12, 4), owner, violated);
            Read(Bits(word, 8, 4), owner, violated);
            return;
        case Opcode::kReplay: {
            const ReplayWord replay{word};
            for (unsigned slot{replay.first}; slot < std::min(replay.first + replay.length, kReplaySlotCount); ++slot) {
                if (owner && !state_.IsOwnedBy(kSharedConstantCount + slot, *owner)) {
                    violated.push_back({Rule::kOwner, 0, kSharedConstantCount + slot});
                } else if (static_cast<Opcode>(Bits(recorded_[slot].word, 24, 8)) != Opcode::kReplay) {
                    Execute(recorded_[slot].word, owner, violated);
                }
            }
            return;
        }
        default: return;
    }
}

void RegisterMachine::Issue(
    const std::uint32_t word, const std::optional<std::uint32_t> owner, std::vector<Obligation>& violated) {
    if (left_to_record_ != 0) {
        state_.Load(kSharedConstantCount + next_slot_, recorder_);
        recorded_[next_slot_] = {word};
        next_slot_ = (next_slot_ + 1) % kReplaySlotCount;
        --left_to_record_;
        if (is_executing_) {
            Execute(word, owner, violated);
        }
        return;
    }
    if (static_cast<Opcode>(Bits(word, 24, 8)) == Opcode::kReplay && ReplayWord{word}.is_recording) {
        const ReplayWord replay{word};
        next_slot_ = replay.first;
        left_to_record_ = replay.length;
        is_executing_ = replay.is_executing;
        recorder_ = owner;
        return;
    }
    Execute(word, owner, violated);
}

}  // namespace tt::lint::reference
