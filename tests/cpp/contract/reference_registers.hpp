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
    /** False for a scope that states nothing about the registers. */
    bool is_stated{false};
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
    ProtocolState& state_;
    struct RecordedWord {
        std::uint32_t word{0};
        std::optional<std::uint32_t> owner;
    };

    std::array<RecordedWord, kReplaySlotCount> recorded_{};
    unsigned next_slot_{0};
    unsigned left_to_record_{0};
    bool is_executing_{true};
    const ContractFrame* recorder_{nullptr};

    [[nodiscard]] bool Execute(
        std::uint32_t word, const ContractFrame* contract, std::vector<Obligation>& violated);
    [[nodiscard]] bool Read(
        unsigned index, const ContractFrame* contract, std::vector<Obligation>& violated) const;
    [[nodiscard]] bool Write(unsigned index, const ContractFrame* contract);
    [[nodiscard]] bool Replay(std::uint32_t word, const ContractFrame* contract, std::vector<Obligation>& violated);

public:
    explicit RegisterMachine(ProtocolState& state) : state_(state) {}

    void Reset();
    /** Whether the machine still waits for words to record. Nothing else may happen until it has them. */
    [[nodiscard]] bool IsRecording() const { return left_to_record_ != 0; }
    /**
     * Issues one instruction word on behalf of `contract`, or of code outside of every contract if it is nullptr.
     *
     * Registers that the contract reads although its owner did not load them are appended to `violated`.
     *
     * @return False if the word touches a register that the contract does not declare, or belongs to another function
     * than the recording that it is part of. The contract is wrong then, and the run says nothing about the solver.
     */
    [[nodiscard]] bool Issue(
        std::uint32_t word, const ContractFrame* contract, std::vector<Obligation>& violated);
};

}  // namespace tt::lint::reference
