#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "llvm/ADT/ArrayRef.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instruction.h"
#include "llvm/Support/Error.h"

#include "reference_registers.hpp"
#include "reference_semantics.hpp"

namespace tt::lint::reference {

/**
 * How a run ended.
 *
 * A run with undefined behaviour says nothing about the function, not even up to that point. Unbalanced silent
 * zones and contracts count as undefined, because constructors and destructors always balance them. So does an
 * instruction word that touches a shared register without a declaration in the contract around it.
 */
enum class RunStatus : std::uint8_t { kReturned, kStepLimit, kUndefined };

/** Receives what happens during a run. */
class RunObserver {
public:
    virtual ~RunObserver() = default;
    /**
     * Called for each executed hook, and for each return instruction as the end of the thread.
     *
     * @param is_silent Whether violations are hidden at this point.
     * @param violated Requirements that the concrete state violates.
     */
    virtual void Visit(const llvm::Instruction& site, bool is_silent, llvm::ArrayRef<Obligation> violated) = 0;
    /** Called where an operation scope that is not inside another one starts or ends, and where the thread starts. */
    virtual void EnterRegion() = 0;
    /**
     * Called for each instruction word and each unknown call.
     *
     * @param is_silent Whether violations are hidden at this point.
     * @param found What is wrong with the shared registers and address modes that the instruction uses.
     */
    virtual void UseRegisters(const llvm::Instruction& site, bool is_silent, const RegisterFindings& found) = 0;
    /** Called for each executed branch. */
    virtual void Enter(const llvm::BasicBlock& from, const llvm::BasicBlock& to) = 0;
};

struct Program;
struct RunMemory;

/**
 * Executes one LLVM function whose hooks are marker calls, on concrete values.
 *
 * It supports integers up to 64 bits, loads from constant tables, volatile loads, unknown calls and instruction words
 * for the shared registers. Volatile loads, results of unknown calls and arguments come from a Choices object, and so
 * do the effects of unknown code on the state.
 */
class Interpreter {
    std::unique_ptr<const Program> program_;
    std::unique_ptr<RunMemory> memory_;

    Interpreter(std::unique_ptr<const Program> program, bool tracks_data_registers);

public:
    /**
     * Translates `function`, which must outlive the interpreter. Fails if it contains an unsupported instruction.
     *
     * @param tracks_data_registers Whether an operation may only read what it loaded into LReg[0] to LReg[7] itself.
     */
    [[nodiscard]] static llvm::Expected<Interpreter> Create(
        const llvm::Function& function, bool tracks_data_registers = false);
    Interpreter(Interpreter&&) noexcept;
    Interpreter& operator=(Interpreter&&) noexcept;
    ~Interpreter();

    /** Executes at most `step_limit` instructions. */
    RunStatus Run(Choices& choices, RunObserver& observer, std::size_t step_limit);
    /** Whether the function has instructions whose result can be poison, so that a later step can invalidate a run. */
    [[nodiscard]] bool MayBecomeUndefined() const;
    /** Returns the name of an obligation as the Name functions of reference_semantics.hpp spell it. */
    [[nodiscard]] std::string Name(const Obligation& obligation) const;
};

}  // namespace tt::lint::reference
