#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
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

inline constexpr unsigned kAddressModeCount{8};

/** Returns the address mode whose effect on Dst word `address` of the thread configuration describes, if any. */
[[nodiscard]] std::optional<unsigned> AddressModeAt(std::uint32_t address);
/** Returns the bits of configuration word `value` that matter to the vector unit, which has no fidelity phase. */
[[nodiscard]] std::uint32_t AddressModeContent(std::uint32_t value);

/** What the use of shared registers by one instruction means. */
struct RegisterFindings {
    std::vector<Obligation> violated;
    /** Requirements that the contracts leave undecided. The solver may claim neither outcome. */
    std::vector<Obligation> undecided;
    /** Requirements about which the reference says nothing, because it does not know what the operation loads. */
    std::vector<Obligation> unjudged;

    void Clear() { *this = {}; }
};

/** Contents that each operation loads into address modes anywhere in the thread. */
class AddressModePlan {
public:
    /** An operation with its template arguments, or nullopt for the code outside of every operation. */
    using Operation = std::optional<std::uint32_t>;

private:
    struct Loads {
        std::array<std::set<std::uint32_t>, kAddressModeCount> contents;
        bool has_unknown_words{false};
        bool has_unknown_calls{false};
    };
    std::map<Operation, Loads> loads_;
    bool has_unknown_calls_{false};

public:
    void Add(const Operation operation, const unsigned mode, const std::uint32_t content) {
        loads_[operation].contents.at(mode).insert(content);
    }
    /** Records that `operation` issues a word whose value is not constant. The solver may know more about it. */
    void AddUnknownWord(const Operation operation) { loads_[operation].has_unknown_words = true; }
    /** Records that `operation` calls an unknown function. Outside of every operation it may run any of them. */
    void AddUnknownCall(Operation operation);
    [[nodiscard]] bool Loads(Operation operation, unsigned mode, std::uint32_t content) const;
    [[nodiscard]] bool LoadsAny(Operation operation, unsigned mode) const;
    [[nodiscard]] bool HasUnknownWords(Operation operation) const;
    [[nodiscard]] bool HasUnknownCalls(Operation operation) const;
};

/**
 * Contents of the shared registers of the MATH thread on Wormhole.
 *
 * It models the macro-operation expander, the replay expander and the SFPU instructions that access shared
 * registers, as the ISA documentation describes them. Every register remembers which operation loaded it. Recorded
 * words act when they are replayed, on behalf of the operation that replays them. SFPLOADMACRO depends on what its
 * sequence selects. If the sequence is not known, because it does not come from immediate numbers, nothing else counts.
 * What a sequence or a replay slot of another operation contains does not count either: using it is the mistake.
 *
 * Data registers count only on request. A load that keeps a half of the register counts as a load of all of it, as the
 * solver documents. Every lane is taken as enabled. Data registers that scheduled instructions of SFPLOADMACRO read are
 * not modelled.
 *
 * SFPLOAD, SFPSTORE and SFPLOADMACRO use an address mode, also when they become a template. ADDR_MOD_SET_Base is taken
 * as set, so that they use the modes 4 to 7. What counts is the content of the mode: it has to be something that the
 * same operation loads itself somewhere in the thread. Mode 7 may also hold zero or have no content.
 *
 * Functions that issue words take the operation of the outermost scope, or nullopt outside of every scope. They return
 * false when the hardware or the contracts leave the behaviour open, so that a run says nothing about the solver.
 */
class RegisterMachine {
public:
    using Operation = AddressModePlan::Operation;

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
    std::array<std::optional<std::uint32_t>, kAddressModeCount> address_modes_{};
    std::array<std::optional<Loader>, kAddressModeCount> unknown_loaders_{};
    bool tracks_data_registers_{false};
    const AddressModePlan* plan_{nullptr};

    [[nodiscard]] static Loader LoaderOf(Operation operation);
    void Read(unsigned index, Operation operation, RegisterFindings& found) const;
    [[nodiscard]] bool IsForeign(unsigned index, Operation operation) const;
    void Write(unsigned index, Operation operation);
    void ReadLocal(unsigned local, Operation operation, RegisterFindings& found) const;
    void WriteLocal(unsigned local, Operation operation);
    void UseAddressMode(unsigned mode, Operation operation, RegisterFindings& found) const;
    void LoadImmediate(std::uint32_t word);
    void Configure(std::uint32_t word, Operation operation);
    [[nodiscard]] bool RunSequence(unsigned sequence, Operation operation, RegisterFindings& found);
    [[nodiscard]] bool ReplaySlots(std::uint32_t word, Operation operation, RegisterFindings& found);
    [[nodiscard]] bool ExpandMacroOperation(std::uint32_t word, Operation operation, RegisterFindings& found);
    [[nodiscard]] bool ExecuteOnSfpu(std::uint32_t word, Operation operation, RegisterFindings& found);
    [[nodiscard]] bool Emit(std::uint32_t word, Operation operation, RegisterFindings& found);

public:
    /** `plan` must outlive the machine. */
    RegisterMachine(const bool tracks_data_registers, const AddressModePlan& plan) :
        tracks_data_registers_(tracks_data_registers), plan_(&plan) {}
    /** Forgets everything, as at the start of a thread. */
    void Reset();
    /** Whether the machine still waits for words to record. Nothing else may happen until it has them. */
    [[nodiscard]] bool IsRecording() const { return left_to_record_ != 0; }
    /** Issues one instruction word and appends what is wrong with the registers that it uses to `found`. */
    [[nodiscard]] bool Issue(std::uint32_t word, Operation operation, RegisterFindings& found);
    /** Writes `value` to word `address` of the thread configuration. Only words of address modes matter here. */
    void WriteThreadConfiguration(std::uint32_t address, std::uint32_t value);
    /** Stores word `index` of the macro-operation template. */
    [[nodiscard]] bool StoreTemplate(unsigned index, std::uint32_t word, Operation operation);
    /**
     * Runs code that the SFPI compiler generated. It may load any data register, and record words of its own in any
     * replay slot. Both count as loads by `operation`.
     */
    void RunCompiledCode(Operation operation, Choices& choices);
    /** Uses the address mode that field `field` of an instruction names, as compiled code does when it reads Dst. */
    void LoadFromDst(unsigned field, Operation operation, RegisterFindings& found) const;
    /**
     * Lets an unknown function read and load any register and program any address mode. What it loads belongs to
     * `operation`. Outside of every scope the function may contain scopes of the operations below `operation_count`.
     */
    void Havoc(Operation operation, std::uint32_t operation_count, Choices& choices, RegisterFindings& found);
};

}  // namespace tt::lint::reference
