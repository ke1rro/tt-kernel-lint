#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/InstrTypes.h"

#include "reference_semantics.hpp"

namespace tt::lint::reference {

/** An inlined function that states a contract about the shared registers. */
struct ContractFrame {
    std::uint32_t owner{0};
    std::uint32_t declared_uses{0};
    std::uint32_t declared_loads{0};
    /** Whether the contract replaces what nested contracts state. */
    bool is_covering{false};
};

/** Finds the functions with a contract in the debug locations of an inlined function. */
class ContractFrames {
    using Key = std::pair<const llvm::DISubprogram*, const llvm::DILocation*>;

    llvm::DenseMap<Key, unsigned> numbers_;
    std::vector<ContractFrame> frames_;

    unsigned Number(Key key);

public:
    /** Registers the contract that the constructor or destructor around `marker` belongs to, if there is one. */
    void Add(const llvm::CallBase& marker, EventKind kind);
    /** Returns the number of the contract that the marker opens or closes, or nullopt if it stands alone. */
    [[nodiscard]] std::optional<unsigned> FrameOfMarker(const llvm::Instruction& marker) const;
    /** Returns the contracts around `instruction`, the innermost one first. */
    [[nodiscard]] llvm::SmallVector<unsigned, 2> Around(const llvm::Instruction& instruction) const;
    [[nodiscard]] const ContractFrame& Get(const unsigned number) const { return frames_[number]; }
};

/**
 * Contents of the programmable SFPU constants and of the replay buffer.
 *
 * Every register remembers who loaded it. Instruction words are executed as the Tensix coprocessor does: a recorded
 * word acts when its slot is replayed, on behalf of the function that replays it.
 */
class RegisterMachine {
    struct Recorded {
        std::uint32_t word{0};
    };

    ProtocolState& state_;
    std::array<Recorded, kReplaySlotCount> recorded_;
    unsigned next_slot_{0};
    unsigned left_to_record_{0};
    bool is_executing_{true};
    std::optional<std::uint32_t> recorder_;

    void Execute(std::uint32_t word, std::optional<std::uint32_t> owner, std::vector<Obligation>& violated);
    void Read(unsigned local_register, std::optional<std::uint32_t> owner, std::vector<Obligation>& violated) const;

public:
    explicit RegisterMachine(ProtocolState& state) : state_(state) {}

    void Reset();
    /**
     * Issues one instruction word on behalf of `owner`, or of code outside of every contract if there is no owner.
     *
     * Registers that `owner` reads although it did not load them are appended to `violated`.
     */
    void Issue(std::uint32_t word, std::optional<std::uint32_t> owner, std::vector<Obligation>& violated);
};

}  // namespace tt::lint::reference
