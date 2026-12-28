#pragma once

#include <functional>
#include <memory>

#include "llvm/IR/Function.h"
#include "llvm/IR/Module.h"

namespace tt::lint::soundness {

/** Tells whether a candidate still shows the behaviour that a reduction has to keep. */
using Predicate = std::function<bool(llvm::Function&)>;

/**
 * Removes and simplifies instructions of `function` as long as `is_interesting` holds.
 *
 * It returns a copy of the module of `function` in which no single step of the reducer keeps the behaviour. The
 * original is not changed. `function` itself must satisfy the predicate.
 */
[[nodiscard]] std::unique_ptr<llvm::Module> Reduce(const llvm::Function& function, const Predicate& is_interesting);

}  // namespace tt::lint::soundness
