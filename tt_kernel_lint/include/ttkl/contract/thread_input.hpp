#pragma once

#include <cstdint>
#include <set>
#include <string_view>

#include "llvm/IR/Dominators.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Value.h"

namespace tt::lint::contract {

/** Data that a thread receives and does not compute itself. */
enum class ThreadInput : std::uint8_t {
    /** Pointers and sizes of circular buffers. The host sets them up, and other threads move them. */
    kCircularBuffer,
    /** Arguments that the host passes to the kernel at run time. */
    kRuntimeArgument,
    /** Registers of the device, semaphores and other memory that the program reads as volatile. */
    kHardware,
};

/** Returns a stable name for machine-readable output. */
[[nodiscard]] std::string_view ThreadInputName(ThreadInput input);

struct ValueOrigin {
    std::set<ThreadInput> inputs;
    /** True if the value may also depend on memory or on a function argument whose content could not be traced. */
    bool is_partial{false};
};

/** Finds the inputs behind the values of one function, which must not change while the tracer is used. */
class OriginTracer {
    llvm::DominatorTree dominators_;

public:
    explicit OriginTracer(llvm::Function& function) : dominators_(function) {}

    /**
     * Collects the inputs that `value` depends on, through operands, local memory and the branches that select it.
     *
     * The dependence is syntactic. A value with an input may still be the same for every input. A value without inputs
     * and with a complete origin is determined by the code of the thread.
     */
    [[nodiscard]] ValueOrigin Trace(const llvm::Value& value) const;
};

}  // namespace tt::lint::contract
