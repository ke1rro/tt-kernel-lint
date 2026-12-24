#pragma once

#include "llvm/ADT/StringRef.h"

namespace tt::lint::contract {

/** Contents of the files that CMake embeds in the library. */
extern const llvm::StringLiteral kContractsYaml;
extern const llvm::StringLiteral kSanitizerApiHeader;
extern const llvm::StringLiteral kLlkAssertHeader;

}  // namespace tt::lint::contract
