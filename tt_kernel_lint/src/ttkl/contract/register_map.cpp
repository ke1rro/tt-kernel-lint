#include "ttkl/contract/register_map.hpp"

#include <optional>
#include <utility>

#include "llvm/ADT/StringMap.h"

#include "../error_util.hpp"

namespace tt::lint::contract {
namespace {

constexpr const char* kUnknownRegisterMessage{"cfg_defines.h does not define the register '{0}' of the contracts"};
constexpr const char* kWideRegisterMessage{"the register '{0}' has more than one word; its contract needs a mask"};

struct Definition {
    StateSpace space{StateSpace::kConfig};
    std::uint32_t address{0};
    std::optional<std::uint32_t> mask;
};

llvm::StringMap<Definition> ParseDefinitions(const llvm::StringRef text) {
    constexpr llvm::StringLiteral kSection{"// Registers for "};
    llvm::StringMap<Definition> result;
    auto space{StateSpace::kConfig};
    for (auto rest{text}; !rest.empty();) {
        const auto [line, next]{rest.split('\n')};
        rest = next;
        if (line.starts_with(kSection)) {
            space = line.contains("THREAD") ? StateSpace::kThreadConfig : StateSpace::kConfig;
            continue;
        }
        auto [name, number]{line.trim().split(' ').second.trim().split(' ')};
        std::uint32_t value{0};
        const bool is_word{!number.trim().getAsInteger(0, value)};
        if (name.consume_back("_ADDR32") && is_word) {
            auto& definition{result[name]};
            definition.space = space;
            definition.address = value;
        } else if (name.consume_back("_MASK") && is_word) {
            result[name].mask = value;
        }
    }
    return result;
}

}  // namespace

llvm::Expected<RegisterMap> RegisterMap::Resolve(
    const ContractLibrary& library, const Architecture architecture, const llvm::StringRef definitions) {
    const auto known{ParseDefinitions(definitions)};
    const auto append{
        [&](const std::vector<RegisterReference>& references, std::vector<RegisterBits>& target) -> llvm::Error {
            for (const auto& [name, word, mask] : references) {
                const auto found{known.find(name)};
                if (found == known.end()) {
                    return MakeError(kUnknownRegisterMessage, name);
                }
                const auto& definition{found->second};
                if (!mask && !definition.mask) {
                    return MakeError(kWideRegisterMessage, name);
                }
                target.push_back({definition.space, definition.address + word, mask ? *mask : *definition.mask});
            }
            return llvm::Error::success();
        }};
    RegisterMap result;
    for (const auto& entry : library.fields) {
        if (AppliesTo(entry.architectures, architecture)) {
            if (auto error{append(entry.registers, result.fields[entry.field])}) {
                return std::move(error);
            }
        }
    }
    for (const auto& entry : library.independent) {
        if (AppliesTo(entry.architectures, architecture)) {
            auto& target{entry.only_in_library ? result.restored_by_library : result.independent};
            if (auto error{append(entry.registers, target)}) {
                return std::move(error);
            }
        }
    }
    return result;
}

}  // namespace tt::lint::contract
