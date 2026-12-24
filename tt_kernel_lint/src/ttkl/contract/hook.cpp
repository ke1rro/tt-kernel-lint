#include "ttkl/contract/hook.hpp"

#include <array>
#include <utility>

#include "llvm/Demangle/Demangle.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"

namespace tt::lint::contract {
namespace {

using llvm::StringRef;

constexpr StringRef kMarker{"void ttc::lowered::Event<"};
constexpr StringRef kAssertion{"ttc::lowered::Assertion(bool)"};
constexpr StringRef kScope{"ttc::lowered::"};
constexpr StringRef kOperand{"llk::san::Operand<(llk::san::Exu)"};

std::vector<StringRef> TemplateArguments(const StringRef text) {
    std::vector<StringRef> result;
    int depth{0};
    std::size_t start{0};
    for (std::size_t i{0}; i < text.size(); ++i) {
        const char character{text[i]};
        if (character == '<' || character == '(') {
            ++depth;
        } else if (character == '>' || character == ')') {
            if (depth == 0) {
                if (i > start) {
                    result.push_back(text.slice(start, i).trim());
                }
                return result;
            }
            --depth;
        } else if (character == ',' && depth == 0) {
            result.push_back(text.slice(start, i).trim());
            start = i + 1;
        }
    }
    return result;
}

std::vector<StringRef> TemplateArgumentsOf(const StringRef type) {
    return TemplateArguments(type.substr(type.find('<') + 1));
}

std::vector<std::uint16_t> StructFields(const StringRef type, Names& names) {
    std::vector<std::uint16_t> result;
    const auto arguments{TemplateArgumentsOf(type)};
    for (const auto field : TemplateArgumentsOf(arguments[1])) {
        result.push_back(names.Intern(field.str()));
    }
    return result;
}

std::uint8_t UnitOf(const StringRef operand) {
    return static_cast<std::uint8_t>(operand.substr(kOperand.size()).front() - '0');
}

UnitFields DescribeUnit(const StringRef type, Names& names) {
    return {UnitOf(TemplateArgumentsOf(type)[0]), StructFields(type, names)};
}

std::optional<HookKind> KindOf(StringRef name) {
    constexpr std::array<std::pair<StringRef, HookKind>, 19> kKinds{{
        {"Configure", HookKind::kConfigure},
        {"Reconfigure", HookKind::kReconfigure},
        {"Init", HookKind::kInit},
        {"Execute", HookKind::kExecute},
        {"Uninit", HookKind::kUninit},
        {"Unsupported", HookKind::kUnsupported},
        {"ThreadInit", HookKind::kThreadInit},
        {"SilentPush", HookKind::kSilentPush},
        {"SilentPop", HookKind::kSilentPop},
        {"WindowOpen", HookKind::kWindowOpen},
        {"WindowUse", HookKind::kWindowUse},
        {"WindowClose", HookKind::kWindowClose},
        {"WindowDrop", HookKind::kWindowDrop},
        {"WindowCover", HookKind::kWindowCover},
        {"RegistersUse", HookKind::kRegistersUse},
        {"RegistersLoad", HookKind::kRegistersLoad},
        {"RegistersForget", HookKind::kRegistersForget},
        {"ContractPush", HookKind::kContractPush},
        {"ContractPop", HookKind::kContractPop},
    }};
    name.consume_front(kScope);
    for (const auto& [spelling, kind] : kKinds) {
        if (spelling == name) {
            return kind;
        }
    }
    return std::nullopt;
}

}  // namespace

RegisterSet RegistersOf(const std::uint32_t cells) {
    RegisterSet registers{0};
    for (std::uint32_t bit{0}; bit < kRegisterBits; ++bit) {
        registers |= static_cast<RegisterSet>((cells >> CellOf(bit)) & 1U) << bit;
    }
    return registers;
}

std::uint32_t CellsOf(const RegisterSet registers) {
    std::uint32_t cells{0};
    for (std::uint32_t bit{0}; bit < kRegisterBits; ++bit) {
        cells |= static_cast<std::uint32_t>((registers >> bit) & 1U) << CellOf(bit);
    }
    return cells;
}

std::uint16_t Names::Intern(const std::string& name) {
    const auto [position, inserted]{ids_.try_emplace(name, static_cast<std::uint16_t>(names_.size()))};
    if (inserted) {
        names_.push_back(name);
    }
    return position->second;
}

std::optional<Hook> DecodeHook(const llvm::CallBase& call, Names& names) {
    const auto* const callee{call.getCalledFunction()};
    if (callee == nullptr || !callee->isDeclaration()) {
        return std::nullopt;
    }
    const auto spelled{llvm::demangle(callee->getName())};
    StringRef text{spelled};
    if (text == kAssertion) {
        Hook hook;
        hook.kind = HookKind::kAssertion;
        hook.site = &call;
        hook.numbers.push_back(call.getArgOperand(0));
        return hook;
    }
    if (!text.consume_front(kMarker)) {
        return std::nullopt;
    }
    const auto arguments{TemplateArguments(text)};
    const auto kind{KindOf(arguments[0])};
    if (!kind) {
        return std::nullopt;
    }

    Hook hook;
    hook.kind = *kind;
    hook.site = &call;
    std::uint8_t operation_unit{0};
    auto subject{arguments[1]};
    if (subject.consume_front("ttc::lowered::Operation<")) {
        const auto parts{TemplateArguments(subject)};
        hook.operation = names.Intern(parts[0].str());
        hook.needs_teardown = parts[2] == "true";
        hook.records = StructFields(parts[3], names);
        hook.units.push_back(DescribeUnit(parts[4], names));
        operation_unit = hook.units.front().unit;
    } else if (subject.consume_front("ttc::lowered::Units<")) {
        for (const auto unit : TemplateArguments(subject)) {
            hook.units.push_back(DescribeUnit(unit, names));
        }
    } else if (*kind == HookKind::kRegistersUse || *kind == HookKind::kRegistersLoad) {
        const auto* const cells{llvm::cast<llvm::ConstantInt>(call.getArgOperand(0))};
        hook.registers = RegistersOf(static_cast<std::uint32_t>(cells->getZExtValue()));
        hook.numbers.push_back(call.getArgOperand(1));
        return hook;
    } else if (subject.consume_front("ttc::lowered::Window<")) {
        subject.consumeInteger(10, hook.window);
        for (const auto& argument : call.args()) {
            hook.numbers.push_back(argument.get());
        }
        return hook;
    }
    for (std::size_t i{2}; i < arguments.size(); ++i) {
        const auto field{arguments[i]};
        if (field == "ttc::lowered::Discarded") {
            continue;
        }
        const bool is_operand{field.starts_with(kOperand)};
        const Slot slot{
            is_operand ? UnitOf(field) : operation_unit,
            is_operand ? Bank::kOperand : Bank::kRecord,
            names.Intern(field.str())};
        hook.arguments.push_back({slot, call.getArgOperand(static_cast<unsigned>(i - 2))});
    }
    return hook;
}

}  // namespace tt::lint::contract
