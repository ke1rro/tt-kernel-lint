#include "reference_semantics.hpp"

#include <algorithm>
#include <cassert>

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/IR/Function.h"

namespace tt::lint::reference {
namespace {

using llvm::StringRef;

constexpr unsigned kDestinationWindow{0};
constexpr unsigned kUnmatchedWindow{3};

constexpr bool IsSection(const unsigned window) { return window == kDestinationWindow || window == kUnmatchedWindow; }

StringRef RuleName(const Rule rule) {
    switch (rule) {
        case Rule::kSeat: return "seat";
        case Rule::kLive: return "live";
        case Rule::kField: return "field";
        case Rule::kSnapshot: return "snapshot";
        case Rule::kDuty: return "duty";
        case Rule::kWindow: return "window";
        case Rule::kBalance: return "balance";
        case Rule::kAssertion: return "assertion";
        case Rule::kOwner: return "owner";
        case Rule::kAddressMode: return "address-mode";
        case Rule::kStartup: return "startup";
    }
    return "none";
}

std::size_t MatchingBracket(const StringRef text, const std::size_t open) {
    int depth{0};
    for (std::size_t position{open}; position < text.size(); ++position) {
        depth += text[position] == '<' ? 1 : 0;
        depth -= text[position] == '>' ? 1 : 0;
        if (depth == 0) {
            return position;
        }
    }
    return StringRef::npos;
}

llvm::SmallVector<StringRef, 8> Parameters(const StringRef type) {
    llvm::SmallVector<StringRef, 8> result;
    const auto open{type.find('<')};
    if (open == StringRef::npos) {
        return result;
    }
    const auto close{MatchingBracket(type, open)};
    int depth{0};
    std::size_t begin{open + 1};
    for (std::size_t position{begin}; position <= close; ++position) {
        const char symbol{type[position]};
        const bool is_end{position == close};
        if (is_end || (symbol == ',' && depth == 0)) {
            if (const auto parameter{type.slice(begin, position).trim()}; !parameter.empty()) {
                result.push_back(parameter);
            }
            begin = position + 1;
        }
        depth += symbol == '<' ? 1 : 0;
        depth -= symbol == '>' ? 1 : 0;
    }
    return result;
}

StringRef TemplateName(const StringRef type) {
    return type.take_until([](const char symbol) { return symbol == '<'; });
}

StringRef LastComponent(const StringRef name) { return name.substr(name.rfind(':') + 1); }

std::optional<unsigned> UnitInside(const StringRef text) {
    const auto position{text.find("Exu)")};
    if (position == StringRef::npos) {
        return std::nullopt;
    }
    return static_cast<unsigned>(text[position + StringRef{"Exu)"}.size()] - '0');
}

std::optional<EventKind> KindOf(const StringRef name) {
    return llvm::StringSwitch<std::optional<EventKind>>(name)
        .Case("ThreadInit", EventKind::kThreadInit)
        .Case("Configure", EventKind::kConfigure)
        .Case("Reconfigure", EventKind::kReconfigure)
        .Case("Init", EventKind::kInit)
        .Case("Execute", EventKind::kExecute)
        .Case("Uninit", EventKind::kUninit)
        .Case("Unsupported", EventKind::kUndescribed)
        .Case("WindowUnstated", EventKind::kRemark)
        .Case("WindowOpen", EventKind::kOpen)
        .Case("WindowUse", EventKind::kUse)
        .Case("WindowCover", EventKind::kCover)
        .Case("WindowClose", EventKind::kClose)
        .Case("WindowDrop", EventKind::kDrop)
        .Case("WindowSet", EventKind::kSet)
        .Case("SilentPush", EventKind::kSilentPush)
        .Case("SilentPop", EventKind::kSilentPop)
        .Case("OperationEnter", EventKind::kEnterOperation)
        .Case("OperationLeave", EventKind::kLeaveOperation)
        .Default(std::nullopt);
}

std::optional<unsigned> WindowNumber(const StringRef subject) {
    return llvm::StringSwitch<std::optional<unsigned>>(subject)
        .Case("llk::san::DestSection", 0)
        .Case("llk::san::ReadableTiles", 1)
        .Case("llk::san::WritableTiles", 2)
        .Case("llk::san::UnmatchedSection", kUnmatchedWindow)
        .Default(std::nullopt);
}

}  // namespace

std::uint64_t NextRandom(std::uint64_t& seed) {
    seed += 0x9e3779b97f4a7c15U;
    std::uint64_t mixed{seed};
    mixed = (mixed ^ (mixed >> 30U)) * 0xbf58476d1ce4e5b9U;
    mixed = (mixed ^ (mixed >> 27U)) * 0x94d049bb133111ebU;
    return mixed ^ (mixed >> 31U);
}

std::string NameUnitObligation(const Rule rule, const unsigned unit) {
    return (RuleName(rule) + ":unit" + llvm::Twine(unit)).str();
}

std::string NameFieldObligation(const Rule rule, const StringRef field) { return (RuleName(rule) + ":" + field).str(); }

std::string NameWindowObligation(const Rule rule, const unsigned window, const std::uint32_t instance) {
    return (RuleName(rule) + ":" + llvm::Twine(window) + "[" + llvm::Twine(instance) + "]").str();
}

std::string NameWholeWindow(const unsigned window) { return ("window:" + llvm::Twine(window) + "[*]").str(); }

std::string NameRegisterObligation(const std::uint32_t register_index) {
    return ("owner:register" + llvm::Twine(register_index)).str();
}

std::string NameAddressModeObligation(const std::uint32_t mode) {
    return (RuleName(Rule::kAddressMode) + ":" + llvm::Twine(mode)).str();
}

std::string NameAssertion() { return "assertion"; }

std::uint32_t Vocabulary::AddOperation(const StringRef name, const unsigned unit, const bool may_stay_open) {
    const auto [position, inserted]{operations_.try_emplace(name.str(), operation_units_.size())};
    if (inserted) {
        operation_units_.push_back(unit);
        may_stay_open_.push_back(may_stay_open);
    }
    return position->second;
}

std::uint32_t Vocabulary::AddOwner(const StringRef name) {
    return owners_.try_emplace(name.str(), static_cast<std::uint32_t>(owners_.size())).first->second;
}

std::uint32_t Vocabulary::AddField(const StringRef name, const unsigned unit, const bool is_parameter) {
    const auto [position, inserted]{fields_.try_emplace(name.str(), field_names_.size())};
    if (inserted) {
        field_names_.push_back(name.str());
        field_units_.push_back(unit);
        is_parameter_.push_back(is_parameter);
    }
    return position->second;
}

std::optional<Event> DecodeMarker(const llvm::CallBase& call, Vocabulary& vocabulary) {
    const auto* const callee{call.getCalledFunction()};
    if (callee == nullptr || !callee->isDeclaration()) {
        return std::nullopt;
    }
    const auto demangled{llvm::demangle(callee->getName())};
    const StringRef text{demangled};
    if (text == "ttkl::marker::Assertion(bool, char const*, char const*)") {
        Event event;
        event.kind = EventKind::kAssertion;
        return event;
    }
    const auto name{TemplateName(text)};
    if (name != "void ttkl::marker::Event") {
        return std::nullopt;
    }
    const auto parameters{Parameters(text)};
    const auto kind{KindOf(LastComponent(parameters.front()))};
    if (!kind) {
        return std::nullopt;
    }
    Event event;
    event.kind = *kind;
    const auto subject{parameters[1]};
    const auto subject_name{LastComponent(TemplateName(subject))};
    const auto subject_parameters{Parameters(subject)};
    if (subject_name == "Operation") {
        event.unit = *UnitInside(subject_parameters[1]);
        const bool may_stay_open{subject_parameters.size() > 5 && subject_parameters[5] == "true"};
        event.operation = vocabulary.AddOperation(subject_parameters[0], event.unit, may_stay_open);
        event.needs_uninit = subject_parameters[2] == "true";
        for (const auto field : Parameters(Parameters(subject_parameters[3])[1])) {
            vocabulary.AddField(field, event.unit, true);
        }
        for (const auto field : Parameters(Parameters(subject_parameters[4])[1])) {
            vocabulary.AddField(field, event.unit, false);
        }
    } else if (subject_name == "Units") {
        for (const auto group : subject_parameters) {
            for (const auto field : Parameters(Parameters(group)[1])) {
                vocabulary.AddField(field, *UnitInside(group), false);
            }
        }
    } else if (subject_name == "Owner") {
        event.owner = vocabulary.AddOwner(subject);
    } else if (const auto window{WindowNumber(subject)}) {
        event.window = *window;
    }
    for (const auto field : llvm::drop_begin(parameters, 2)) {
        const auto field_name{LastComponent(field)};
        if (field_name == "Discarded" || field_name == "Number") {
            event.fields.emplace_back();
            continue;
        }
        const auto unit{UnitInside(field)};
        const bool is_parameter{!unit.has_value()};
        event.fields.push_back({vocabulary.AddField(field, unit.value_or(event.unit), is_parameter), is_parameter});
    }
    return event;
}

ProtocolState::ProtocolState(const Vocabulary& vocabulary, const llvm::ArrayRef<std::uint32_t> likely_values) :
    vocabulary_(vocabulary), likely_values_(likely_values) {
    Reset();
}

void ProtocolState::Reset() {
    units_.fill({});
    current_.assign(vocabulary_.field_count(), std::nullopt);
    snapshot_.assign(vocabulary_.field_count(), std::nullopt);
    parameters_.assign(vocabulary_.field_count(), std::nullopt);
    for (auto& window : held_) {
        window.clear();
    }
    programmed_.clear();
    silent_ = 0;
}

std::uint32_t ProtocolState::Held(const unsigned window, const std::uint32_t instance) const {
    const auto position{held_[window].find(instance)};
    return position != held_[window].end() ? position->second : 0;
}

void ProtocolState::SetHeld(const unsigned window, const std::uint32_t instance, const std::uint32_t count) {
    if (count == 0) {
        held_[window].erase(instance);
    } else {
        held_[window][instance] = count;
    }
}

ProtocolState::Field ProtocolState::Scramble(const Field value, std::uint64_t& seed) const {
    constexpr unsigned kOutcomes{8};
    const auto random{NextRandom(seed)};
    switch (random % kOutcomes) {
        case 0: return std::nullopt;
        case 1:
        case 2: return value;
        case 3: return static_cast<std::uint32_t>(random >> 32U);
        default: return likely_values_[(random >> 32U) % likely_values_.size()];
    }
}

void ProtocolState::ResetUnit(const unsigned unit) {
    units_[unit] = {};
    for (std::uint32_t field{0}; field < current_.size(); ++field) {
        if (vocabulary_.FieldUnit(field) == unit) {
            current_[field].reset();
            snapshot_[field].reset();
            parameters_[field].reset();
        }
    }
}

void ProtocolState::HavocOperation(const unsigned unit, std::uint64_t& seed) {
    llvm::SmallVector<std::uint32_t, 4> operations;
    for (std::uint32_t operation{0}; operation < vocabulary_.operation_count(); ++operation) {
        if (vocabulary_.OperationUnit(operation) == unit) {
            operations.push_back(operation);
        }
    }
    if (operations.empty() || NextRandom(seed) % 4 == 0) {
        return;
    }
    units_[unit].seat = operations[NextRandom(seed) % operations.size()];
    units_[unit].is_live = NextRandom(seed) % 4 != 0;
    if (units_[unit].duty && NextRandom(seed) % 2 != 0) {
        units_[unit].duty = operations[NextRandom(seed) % operations.size()];
    }
    for (std::uint32_t field{0}; field < current_.size(); ++field) {
        if (vocabulary_.FieldUnit(field) == unit) {
            auto& recorded{vocabulary_.IsParameter(field) ? parameters_[field] : snapshot_[field]};
            recorded = Scramble(recorded, seed);
        }
    }
}

void ProtocolState::HavocUnset(Choices& choices) {
    std::uint64_t seed{choices.Value(64)};
    for (unsigned unit{0}; unit < kUnitCount; ++unit) {
        units_[unit].is_started |= NextRandom(seed) % 2 != 0;
        if (!units_[unit].seat) {
            HavocOperation(unit, seed);
        }
    }
    for (std::uint32_t field{0}; field < current_.size(); ++field) {
        if (!vocabulary_.IsParameter(field) && !current_[field]) {
            current_[field] = Scramble(current_[field], seed);
        }
    }
}

void ProtocolState::Program(const std::uint32_t address, const Event& event) {
    auto& programmed{programmed_[address]};
    if (event.kind == EventKind::kInit) {
        programmed.operations.insert(event.operation);
        return;
    }
    for (const auto& field : event.fields) {
        if (field.number) {
            programmed.fields.insert(*field.number);
        }
    }
}

void ProtocolState::Overwrite(const std::uint32_t address, Choices& choices) {
    const auto position{programmed_.find(address)};
    if (position == programmed_.end()) {
        return;
    }
    std::uint64_t seed{choices.Value(64)};
    for (unsigned unit{0}; unit < kUnitCount; ++unit) {
        if (units_[unit].seat && position->second.operations.contains(*units_[unit].seat)) {
            HavocOperation(unit, seed);
        }
    }
    for (const auto field : position->second.fields) {
        current_[field] = Scramble(current_[field], seed);
    }
}

void ProtocolState::ProgramUnseated(Choices& choices) {
    std::uint64_t seed{choices.Value(64)};
    for (unsigned unit{0}; unit < kUnitCount; ++unit) {
        if (!units_[unit].seat) {
            HavocOperation(unit, seed);
        }
    }
}

void ProtocolState::HavocUnit(const unsigned unit, Choices& choices) {
    constexpr unsigned kEffects{4};
    const auto effect{choices.Pick(kEffects)};
    if (effect == 0) {
        return;
    }
    if (effect == 1) {
        ResetUnit(unit);
        return;
    }
    std::uint64_t seed{choices.Value(64)};
    units_[unit].is_started = NextRandom(seed) % 2 != 0;
    llvm::SmallVector<std::uint32_t, 4> operations;
    for (std::uint32_t operation{0}; operation < vocabulary_.operation_count(); ++operation) {
        if (vocabulary_.OperationUnit(operation) == unit) {
            operations.push_back(operation);
        }
    }
    if (!operations.empty()) {
        units_[unit].seat = operations[NextRandom(seed) % operations.size()];
        units_[unit].is_live = NextRandom(seed) % 4 != 0;
        units_[unit].duty =
            NextRandom(seed) % 2 != 0 ? std::nullopt : Field{operations[NextRandom(seed) % operations.size()]};
    }
    for (std::uint32_t field{0}; field < current_.size(); ++field) {
        if (vocabulary_.FieldUnit(field) == unit) {
            if (vocabulary_.IsParameter(field)) {
                parameters_[field] = Scramble(parameters_[field], seed);
                continue;
            }
            current_[field] = Scramble(current_[field], seed);
            snapshot_[field] = NextRandom(seed) % 2 != 0 ? current_[field] : Scramble(snapshot_[field], seed);
        }
    }
}

void ProtocolState::Havoc(Choices& choices) {
    for (unsigned unit{0}; unit < kUnitCount; ++unit) {
        HavocUnit(unit, choices);
    }
    constexpr unsigned kEffects{4};
    constexpr std::uint32_t kInstances{64};
    const auto effect{choices.Pick(kEffects)};
    std::uint64_t seed{effect > 1 ? choices.Value(64) : 0};
    for (unsigned window{0}; window < kWindowCount && effect != 0; ++window) {
        for (std::uint32_t instance{0}; instance < (IsSection(window) ? 1 : kInstances); ++instance) {
            SetHeld(window, instance, effect == 1 ? 0 : Scramble(Held(window, instance), seed).value_or(0));
        }
    }
}

void ProtocolState::Initialize(
    const Event& event, const llvm::ArrayRef<std::uint32_t> arguments, std::vector<Obligation>& violated) {
    auto& unit{units_[event.unit]};
    if (unit.duty && *unit.duty != event.operation) {
        violated.push_back({Rule::kDuty, static_cast<std::uint16_t>(event.unit), 0});
    }
    unit.seat = event.operation;
    unit.is_live = true;
    unit.duty = event.needs_uninit ? Field{event.operation} : std::nullopt;
    for (std::uint32_t field{0}; field < snapshot_.size(); ++field) {
        if (vocabulary_.FieldUnit(field) == event.unit) {
            snapshot_[field].reset();
            parameters_[field].reset();
        }
    }
    for (const auto& [field, argument] : llvm::zip_equal(event.fields, arguments)) {
        if (field.number) {
            (field.is_parameter ? parameters_ : snapshot_)[*field.number] = argument;
        }
    }
}

void ProtocolState::RequireSeated(
    const Event& event, const llvm::ArrayRef<std::uint32_t> arguments, std::vector<Obligation>& violated) const {
    const auto& unit{units_[event.unit]};
    const bool is_seated{unit.seat == event.operation};
    if (!is_seated) {
        violated.push_back({Rule::kSeat, static_cast<std::uint16_t>(event.unit), 0});
    } else if (!unit.is_live) {
        violated.push_back({Rule::kLive, static_cast<std::uint16_t>(event.unit), 0});
    }
    for (const auto& [field, argument] : llvm::zip_equal(event.fields, arguments)) {
        if (field.number && (is_seated || !field.is_parameter) &&
            (field.is_parameter ? parameters_ : current_)[*field.number] != argument) {
            violated.push_back({Rule::kField, 0, *field.number});
        }
    }
    for (std::uint32_t field{0}; field < snapshot_.size(); ++field) {
        if (vocabulary_.FieldUnit(field) == event.unit && snapshot_[field] && snapshot_[field] != current_[field]) {
            violated.push_back({Rule::kSnapshot, 0, field});
        }
    }
}

void ProtocolState::ApplyToWindow(
    const Event& event, const llvm::ArrayRef<std::uint32_t> arguments, std::vector<Obligation>& violated) {
    const auto window{static_cast<std::uint16_t>(event.window)};
    const std::uint32_t instance{arguments[0]};
    const std::uint32_t held{Held(window, instance)};
    const std::uint32_t amount{event.kind == EventKind::kDrop ? held : arguments[1]};
    switch (event.kind) {
        case EventKind::kOpen: SetHeld(window, instance, std::max(held, amount)); return;
        case EventKind::kUse:
            if (amount >= held) {
                violated.push_back({Rule::kWindow, window, instance});
            }
            return;
        case EventKind::kCover:
            if (amount > held) {
                violated.push_back({Rule::kWindow, window, instance});
            }
            return;
        case EventKind::kClose:
            if (amount > held) {
                violated.push_back({Rule::kBalance, window, instance});
            }
            SetHeld(window, instance, held - std::min(held, amount));
            return;
        case EventKind::kDrop:
            if (held == 0) {
                violated.push_back({Rule::kBalance, window, instance});
            }
            SetHeld(window, instance, 0);
            return;
        case EventKind::kSet: SetHeld(window, instance, amount); return;
        default: return;
    }
}

void ProtocolState::RequireFinished(std::vector<Obligation>& violated) const {
    for (const auto window : {kDestinationWindow, kUnmatchedWindow}) {
        for (const auto& [instance, count] : held_[window]) {
            violated.push_back({Rule::kBalance, static_cast<std::uint16_t>(window), instance});
        }
    }
    for (unsigned unit{0}; unit < kUnitCount; ++unit) {
        if (units_[unit].duty && !vocabulary_.MayStayOpen(*units_[unit].duty)) {
            violated.push_back({Rule::kDuty, static_cast<std::uint16_t>(unit), 0});
        }
    }
}

void ProtocolState::Apply(
    const Event& event, const llvm::ArrayRef<std::uint32_t> arguments, std::vector<Obligation>& violated) {
    switch (event.kind) {
        case EventKind::kThreadInit: Reset(); return;
        case EventKind::kConfigure:
            for (auto& unit : units_) {
                unit.is_started = true;
            }
            [[fallthrough]];
        case EventKind::kReconfigure:
            for (const auto& [field, argument] : llvm::zip_equal(event.fields, arguments)) {
                if (field.number) {
                    current_[*field.number] = argument;
                }
            }
            return;
        case EventKind::kInit: Initialize(event, arguments, violated); return;
        case EventKind::kExecute:
            if (!units_[event.unit].is_started) {
                violated.push_back({Rule::kStartup, static_cast<std::uint16_t>(event.unit), 0});
            }
            RequireSeated(event, arguments, violated);
            units_[event.unit].is_live = true;
            return;
        case EventKind::kUninit:
            RequireSeated(event, arguments, violated);
            units_[event.unit].is_live = false;
            units_[event.unit].duty.reset();
            return;
        case EventKind::kOpen:
        case EventKind::kUse:
        case EventKind::kCover:
        case EventKind::kClose:
        case EventKind::kSet:
        case EventKind::kDrop: ApplyToWindow(event, arguments, violated); return;
        case EventKind::kSilentPush: ++silent_; return;
        case EventKind::kSilentPop: --silent_; return;
        case EventKind::kUndescribed:
        case EventKind::kRemark:
        case EventKind::kEnterOperation:
        case EventKind::kLeaveOperation: return;
        case EventKind::kAssertion:
            if (arguments[0] == 0) {
                violated.push_back({Rule::kAssertion, 0, 0});
            }
            return;
        case EventKind::kExit: RequireFinished(violated); return;
    }
}

}  // namespace tt::lint::reference
