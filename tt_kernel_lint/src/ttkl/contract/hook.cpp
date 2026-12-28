#include "ttkl/contract/hook.hpp"

#include <array>
#include <utility>

#include "llvm/ADT/StringRef.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/IR/Function.h"

namespace tt::lint::contract {
namespace {

using llvm::StringRef;

constexpr StringRef kMarker{"void ttkl::marker::Event<"};
constexpr StringRef kAssertion{"ttkl::marker::Assertion(bool, char const*, char const*)"};
constexpr StringRef kScope{"ttkl::marker::"};
constexpr StringRef kLibraryScope{"llk::san::"};
constexpr StringRef kOperandPrefix{"llk::san::Operand<(llk::san::Exu)"};

std::vector<StringRef> SplitTemplateArguments(const StringRef text) {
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
    return SplitTemplateArguments(type.substr(type.find('<') + 1));
}

std::vector<std::uint32_t> StructFields(const StringRef type, Names& names) {
    std::vector<std::uint32_t> result;
    const auto arguments{TemplateArgumentsOf(type)};
    for (const auto field : TemplateArgumentsOf(arguments[1])) {
        result.push_back(names.Intern(field.str()));
    }
    return result;
}

std::uint8_t UnitOf(const StringRef operand) {
    return static_cast<std::uint8_t>(operand.substr(kOperandPrefix.size()).front() - '0');
}

UnitFields DescribeUnit(const StringRef type, Names& names) {
    return {UnitOf(TemplateArgumentsOf(type)[0]), StructFields(type, names)};
}

template <class T, std::size_t Size>
std::optional<T> Find(const std::array<std::pair<StringRef, T>, Size>& table, const StringRef name) {
    for (const auto& [spelling, value] : table) {
        if (name == spelling) {
            return value;
        }
    }
    return std::nullopt;
}

std::optional<HookKind> KindOf(StringRef name) {
    constexpr auto kKinds{std::to_array<std::pair<StringRef, HookKind>>({
        {"Configure", HookKind::kConfigure},
        {"Reconfigure", HookKind::kReconfigure},
        {"Init", HookKind::kInit},
        {"Execute", HookKind::kExecute},
        {"Uninit", HookKind::kUninit},
        {"Keep", HookKind::kKeep},
        {"Unsupported", HookKind::kUnsupported},
        {"ThreadInit", HookKind::kThreadInit},
        {"SilentPush", HookKind::kSilentPush},
        {"SilentPop", HookKind::kSilentPop},
        {"WindowOpen", HookKind::kWindowOpen},
        {"WindowUse", HookKind::kWindowUse},
        {"WindowCover", HookKind::kWindowCover},
        {"WindowClose", HookKind::kWindowClose},
        {"WindowSet", HookKind::kWindowSet},
        {"WindowDrop", HookKind::kWindowDrop},
        {"WindowUnstated", HookKind::kWindowUnstated},
        {"WindowBase", HookKind::kWindowBase},
        {"OperationEnter", HookKind::kOperationEnter},
        {"OperationLeave", HookKind::kOperationLeave},
    })};
    name.consume_front(kScope);
    return Find(kKinds, name);
}

std::optional<Window> WindowOf(StringRef name) {
    constexpr auto kWindows{std::to_array<std::pair<StringRef, Window>>({
        {"DestSection", Window::kDestSection},
        {"ReadableTiles", Window::kReadableTiles},
        {"WritableTiles", Window::kWritableTiles},
        {"UnmatchedSection", Window::kUnmatchedSection},
    })};
    name.consume_front(kLibraryScope);
    return Find(kWindows, name);
}

constexpr bool NamesWindow(const HookKind kind) { return IsWindow(kind) || kind == HookKind::kWindowBase; }

bool DecodeSubject(StringRef subject, Hook& hook, Names& names) {
    if (subject.consume_front("ttkl::marker::Operation<")) {
        const auto parts{SplitTemplateArguments(subject)};
        hook.operation = names.Intern(parts[0].str());
        hook.needs_teardown = parts[2] == "true";
        hook.may_stay_open = parts.size() > 5 && parts[5] == "true";
        hook.records = StructFields(parts[3], names);
        hook.units.push_back(DescribeUnit(parts[4], names));
        return true;
    }
    if (subject.consume_front("ttkl::marker::Units<")) {
        for (const auto unit : SplitTemplateArguments(subject)) {
            hook.units.push_back(DescribeUnit(unit, names));
        }
        return true;
    }
    if (hook.kind == HookKind::kOperationEnter || hook.kind == HookKind::kOperationLeave) {
        hook.registers.owner = names.Intern(subject.str());
        return true;
    }
    if (NamesWindow(hook.kind)) {
        const auto window{WindowOf(subject)};
        hook.window = window.value_or(Window::kDestSection);
        return window.has_value();
    }
    return subject == "void";
}

}  // namespace

std::optional<std::uint32_t> OperationOfOwner(llvm::StringRef owner) {
    std::uint32_t operation{0};
    const bool is_owner{owner.consume_front("ttkl::marker::Owner<") && !owner.consumeInteger(10, operation)};
    return is_owner ? std::optional{operation} : std::nullopt;
}

std::uint32_t Names::Intern(const std::string& name) {
    const auto [position, inserted]{ids_.try_emplace(name, static_cast<std::uint32_t>(names_.size()))};
    if (inserted) {
        names_.push_back(name);
    }
    return position->second;
}

bool IsAssertion(const llvm::CallBase& call) {
    const auto* const callee{call.getCalledFunction()};
    return callee != nullptr && callee->isDeclaration() && llvm::demangle(callee->getName()) == kAssertion;
}

std::optional<Hook> DecodeHook(const llvm::CallBase& call, Names& names) {
    const auto* const callee{call.getCalledFunction()};
    if (callee == nullptr || !callee->isDeclaration()) {
        return std::nullopt;
    }
    const auto spelled{llvm::demangle(callee->getName())};
    StringRef text{spelled};
    Hook hook;
    hook.site = &call;
    if (text == kAssertion) {
        hook.kind = HookKind::kAssertion;
        hook.numbers.push_back(call.getArgOperand(0));
        return hook;
    }
    if (!text.consume_front(kMarker)) {
        return std::nullopt;
    }
    const auto arguments{SplitTemplateArguments(text)};
    const auto kind{KindOf(arguments[0])};
    if (!kind) {
        return std::nullopt;
    }
    hook.kind = *kind;
    if (!DecodeSubject(arguments[1], hook, names)) {
        return std::nullopt;
    }
    if (NamesWindow(hook.kind)) {
        for (const auto& argument : call.args()) {
            hook.numbers.push_back(argument.get());
        }
        return hook;
    }
    for (std::size_t i{2}; i < arguments.size(); ++i) {
        const auto field{arguments[i]};
        if (field == "ttkl::marker::Discarded") {
            continue;
        }
        const bool is_operand{field.starts_with(kOperandPrefix)};
        const Slot slot{
            is_operand ? UnitOf(field) : hook.units.front().unit,
            is_operand ? Bank::kOperand : Bank::kRecord,
            names.Intern(field.str())};
        hook.arguments.push_back({slot, call.getArgOperand(static_cast<unsigned>(i - 2))});
    }
    return hook;
}

}  // namespace tt::lint::contract
