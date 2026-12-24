#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "llvm/ADT/SmallVector.h"

#include "reference_semantics.hpp"

namespace tt::lint::reference {

/**
 * Shared registers 0 to 15 are the destinations of SFPCONFIG. The slots of the replay buffer follow, and then the data
 * registers LReg[0] to LReg[7].
 */
inline constexpr unsigned kSfpuRegisterCount{16};
inline constexpr unsigned kReplaySlotCount{32};
inline constexpr unsigned kFirstDataRegister{kSfpuRegisterCount + kReplaySlotCount};
inline constexpr unsigned kDataRegisterCount{8};
inline constexpr unsigned kRegisterCount{kFirstDataRegister + kDataRegisterCount};
inline constexpr unsigned kTemplateWordCount{9};

/** Returns whether shared register `index` is a replay slot or a sequence, whose content decides what else is read. */
[[nodiscard]] constexpr bool RunsOtherWords(const unsigned index) {
    constexpr unsigned kFirstSequence{4};
    constexpr unsigned kLastSequence{7};
    return (index >= kFirstSequence && index <= kLastSequence) ||
           (index >= kSfpuRegisterCount && index < kFirstDataRegister);
}

/**
 * Contents of the shared registers of the MATH thread on Wormhole.
 *
 * It models the macro-operation expander, the replay expander and the SFPU instructions that access shared
 * registers, as the ISA documentation describes them. Every register remembers which operation loaded it. Recorded
 * words act when they are replayed, on behalf of the operation that replays them. SFPLOADMACRO depends on what its
 * sequence selects. If the sequence is not known, because it does not come from immediate numbers, nothing else counts.
 *
 * Data registers count only on request. A load that keeps a half of the register counts as a load of all of it, as the
 * solver documents. Every lane is taken as enabled. Data registers that scheduled instructions of SFPLOADMACRO read are
 * not modelled.
 *
 * Functions that issue words take the operation of the outermost scope, or nullopt outside of every scope. They return
 * false when the hardware or the contracts leave the behaviour open, so that a run says nothing about the solver.
 */
class RegisterMachine {
public:
    using Operation = std::optional<std::uint32_t>;

private:
    enum class Origin : std::uint8_t { kReset, kUnreported, kOperation };
    struct Loader {
        Origin origin{Origin::kReset};
        std::uint32_t operation{0};
        friend bool operator==(const Loader&, const Loader&) = default;
    };
    struct Word {
        std::uint32_t bits{0};
        Loader loader;
    };

    std::array<Loader, kRegisterCount> loaders_{};
    std::array<std::optional<std::uint32_t>, kReplaySlotCount> recorded_{};
    std::array<std::optional<Word>, kTemplateWordCount> templates_{};
    std::array<std::optional<std::uint32_t>, 4> sequences_{};
    std::optional<std::uint32_t> first_local_;
    std::uint32_t skip_mask_{0};
    unsigned next_slot_{0};
    unsigned left_to_record_{0};
    bool is_executing_{true};
    bool tracks_data_registers_{false};

    [[nodiscard]] static Loader LoaderOf(Operation operation);
    void Read(unsigned index, Operation operation, std::vector<Obligation>& violated) const;
    void Write(unsigned index, Operation operation);
    void ReadLocal(unsigned local, Operation operation, std::vector<Obligation>& violated) const;
    void WriteLocal(unsigned local, Operation operation);
    void LoadImmediate(std::uint32_t word);
    void Configure(std::uint32_t word, Operation operation);
    [[nodiscard]] bool RunSequence(unsigned sequence, Operation operation, std::vector<Obligation>& violated);
    [[nodiscard]] bool ReplaySlots(std::uint32_t word, Operation operation, std::vector<Obligation>& violated);
    [[nodiscard]] bool ExpandMacroOperation(std::uint32_t word, Operation operation, std::vector<Obligation>& violated);
    [[nodiscard]] bool ExecuteOnSfpu(std::uint32_t word, Operation operation, std::vector<Obligation>& violated);
    [[nodiscard]] bool Emit(std::uint32_t word, Operation operation, std::vector<Obligation>& violated);

public:
    explicit RegisterMachine(const bool tracks_data_registers) : tracks_data_registers_(tracks_data_registers) {}
    /** Forgets everything, as at the start of a thread. */
    void Reset();
    /** Whether the machine still waits for words to record. Nothing else may happen until it has them. */
    [[nodiscard]] bool IsRecording() const { return left_to_record_ != 0; }
    /** Issues one instruction word. Registers that `operation` reads but did not load are appended to `violated`. */
    [[nodiscard]] bool Issue(std::uint32_t word, Operation operation, std::vector<Obligation>& violated);
    /** Stores word `index` of the macro-operation template. */
    [[nodiscard]] bool StoreTemplate(unsigned index, std::uint32_t word, Operation operation);
    /**
     * Runs code that the SFPI compiler generated. It may load any data register, and record words of its own in any
     * replay slot. Both count as loads by `operation`.
     */
    void RunCompiledCode(Operation operation, Choices& choices);
    /**
     * Lets an unknown function read and load any register. What it loads belongs to `operation`. Outside of every scope
     * the function may contain scopes of the operations below `operation_count`.
     */
    void Havoc(Operation operation, std::uint32_t operation_count, Choices& choices, std::vector<Obligation>& violated);
};

}  // namespace tt::lint::reference
