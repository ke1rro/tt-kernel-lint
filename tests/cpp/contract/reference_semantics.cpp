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

StringRef TemplateName(const StringRef type) { return type.take_until([](const char symbol) { return symbol == '<'; }); }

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
        .Cases("Configure", "Reconfigure", EventKind::kConfigure)
        .Case("Init", EventKind::kInit)
        .Case("Execute", EventKind::kExecute)
        .Case("Uninit", EventKind::kUninit)
        .Case("Unsupported", EventKind::kUnsupported)
        .Case("RegistersForget", EventKind::kForgetRegisters)
        .Case("WindowOpen", EventKind::kOpen)
        .Case("WindowUse", EventKind::kUse)
        .Case("WindowCover", EventKind::kCover)
        .Case("WindowClose", EventKind::kClose)
        .Case("WindowDrop", EventKind::kDrop)
        .Case("RegistersUse", EventKind::kUseRegisters)
        .Case("RegistersLoad", EventKind::kLoadRegisters)
        .Case("SilentPush", EventKind::kSilentPush)
        .Case("SilentPop", EventKind::kSilentPop)
        .Case("ContractPush", EventKind::kContractPush)
        .Case("ContractPop", EventKind::kContractPop)
        .Default(std::nullopt);
}

std::uint64_t NextRandom(std::uint64_t& seed) {
    seed += 0x9e3779b97f4a7c15U;
    std::uint64_t mixed{seed};
    mixed = (mixed ^ (mixed >> 30U)) * 0xbf58476d1ce4e5b9U;
    mixed = (mixed ^ (mixed >> 27U)) * 0x94d049bb133111ebU;
    return mixed ^ (mixed >> 31U);
}

}  // namespace

std::string NameUnitObligation(const Rule rule, const unsigned unit) {
    return (RuleName(rule) + ":unit" + llvm::Twine(unit)).str();
}

std::string NameFieldObligation(const Rule rule, const StringRef field) {
    return (RuleName(rule) + ":" + field).str();
}

std::string NameWindowObligation(const Rule rule, const unsigned window, const std::uint32_t instance) {
    return (RuleName(rule) + ":" + llvm::Twine(window) + "[" + llvm::Twine(instance) + "]").str();
}

std::string NameWholeWindow(const unsigned window) { return ("window:" + llvm::Twine(window) + "[*]").str(); }

std::string NameRegisterObligation(const std::uint32_t register_index) {
    return ("owner:register" + llvm::Twine(register_index)).str();
}

std::string NameAssertion() { return "assertion"; }

std::uint32_t Vocabulary::AddOperation(const StringRef name, const unsigned unit) {
    const auto [position, inserted]{operations_.try_emplace(name.str(), operation_units_.size())};
    if (inserted) {
        operation_units_.push_back(unit);
    }
    return position->second;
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
    if (text.ends_with("lowered::Assertion(bool)")) {
        Event event;
        event.kind = EventKind::kAssertion;
        return event;
    }
    const auto name{TemplateName(text)};
    if (!name.starts_with("void ") || !name.ends_with("lowered::Event")) {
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
        event.operation = vocabulary.AddOperation(subject_parameters[0], event.unit);
        event.needs_uninit = subject_parameters[2] == "true";
        for (const auto field : Parameters(Parameters(subject_parameters[3])[1])) {
            vocabulary.AddField(field, event.unit, true);
        }
        for (const auto field : Parameters(Parameters(subject_parameters[4])[1])) {
            vocabulary.AddField(field, event.unit, false);
        }
    } else if (subject_name == "Units") {
        for (const auto group : subject_parameters) {
            event.units.push_back(*UnitInside(group));
            for (const auto field : Parameters(Parameters(group)[1])) {
                vocabulary.AddField(field, event.units.back(), false);
            }
        }
    } else if (subject_name == "Window") {
        subject_parameters.front().take_while(llvm::isDigit).getAsInteger(10, event.window);
    }
    for (const auto field : llvm::drop_begin(parameters, 2)) {
        const auto field_name{LastComponent(field)};
        if (field_name == "Discarded" || field_name == "Number") {
            event.fields.emplace_back();
            continue;
        }
        const auto unit{UnitInside(field)};
        const bool is_parameter{!unit.has_value()};
        event.fields.push_back(
            {vocabulary.AddField(field, unit.value_or(event.unit), is_parameter), is_parameter});
    }
    return event;
}

std::uint64_t RegistersOfMask(const std::uint32_t mask) {
    constexpr unsigned kSlotsOfCell{8};
    std::uint64_t registers{0};
    for (unsigned index{0}; index < kRegisterCount; ++index) {
        const unsigned cell{
            index < kSharedConstantCount ? index
                                         : kSharedConstantCount + (index - kSharedConstantCount) / kSlotsOfCell};
        registers |= static_cast<std::uint64_t>((mask >> cell) & 1U) << index;
    }
    return registers;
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
    owners_.fill(std::nullopt);
    silent_ = 0;
    scopes_.clear();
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
    llvm::SmallVector<std::uint32_t, 4> operations;
    for (std::uint32_t operation{0}; operation < vocabulary_.operation_count(); ++operation) {
        if (vocabulary_.OperationUnit(operation) == unit) {
            operations.push_back(operation);
        }
    }
    if (!operations.empty()) {
        units_[unit].seat = operations[NextRandom(seed) % operations.size()];
        units_[unit].is_live = NextRandom(seed) % 4 != 0;
        units_[unit].duty = NextRandom(seed) % 2 != 0 ? std::nullopt : Field{operations[NextRandom(seed) % operations.size()]};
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

void ProtocolState::HavocRegisters(Choices& choices) {
    constexpr unsigned kEffects{3};
    const auto effect{choices.Pick(kEffects)};
    if (effect == 0) {
        return;
    }
    if (effect == 1) {
        owners_.fill(std::nullopt);
        return;
    }
    std::uint64_t seed{choices.Value(64)};
    for (auto& owner : owners_) {
        owner = Scramble(owner, seed);
    }
}

void ProtocolState::HavocEverything(Choices& choices) {
    for (unsigned unit{0}; unit < kUnitCount; ++unit) {
        HavocUnit(unit, choices);
    }
    HavocRegisters(choices);
    constexpr unsigned kEffects{4};
    constexpr std::uint32_t kInstances{64};
    const auto effect{choices.Pick(kEffects)};
    std::uint64_t seed{effect > 1 ? choices.Value(64) : 0};
    for (unsigned window{0}; window < kWindowCount && effect != 0; ++window) {
        for (std::uint32_t instance{0}; instance < (window == kDestinationWindow ? 1 : kInstances); ++instance) {
            SetHeld(window, instance, effect == 1 ? 0 : Scramble(Held(window, instance), seed).value_or(0));
        }
    }
}

void ProtocolState::Load(const unsigned index, const std::optional<std::uint32_t> owner) { owners_[index] = owner; }

bool ProtocolState::IsOwnedBy(const unsigned index, const std::uint32_t owner) const { return owners_[index] == owner; }

bool ProtocolState::MayChange(const unsigned unit) const {
    return llvm::all_of(scopes_, [&](const auto& changed_units) { return llvm::is_contained(changed_units, unit); });
}

void ProtocolState::LeaveContract(Choices& choices) {
    const auto changed_units{std::move(scopes_.back())};
    scopes_.pop_back();
    for (const auto unit : changed_units) {
        if (MayChange(unit)) {
            HavocUnit(unit, choices);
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
        default: return;
    }
}

void ProtocolState::ApplyToRegisters(
    const Event& event, const llvm::ArrayRef<std::uint32_t> arguments, std::vector<Obligation>& violated) {
    const auto registers{RegistersOfMask(arguments[0])};
    const std::uint32_t owner{arguments[1]};
    for (unsigned index{0}; index < kRegisterCount; ++index) {
        if (((registers >> index) & 1U) == 0) {
            continue;
        }
        if (event.kind == EventKind::kLoadRegisters) {
            Load(index, owner);
        } else if (!IsOwnedBy(index, owner)) {
            violated.push_back({Rule::kOwner, 0, index});
        }
    }
}

void ProtocolState::RequireFinished(std::vector<Obligation>& violated) const {
    for (const auto& [instance, count] : held_[kDestinationWindow]) {
        violated.push_back({Rule::kBalance, kDestinationWindow, instance});
    }
    for (unsigned unit{0}; unit < kUnitCount; ++unit) {
        if (units_[unit].duty) {
            violated.push_back({Rule::kDuty, static_cast<std::uint16_t>(unit), 0});
        }
    }
}

bool ProtocolState::CanLeave(const EventKind kind) const {
    return (kind != EventKind::kSilentPop || silent_ != 0) && (kind != EventKind::kContractPop || !scopes_.empty());
}

void ProtocolState::Apply(
    const Event& event,
    const llvm::ArrayRef<std::uint32_t> arguments,
    const llvm::ArrayRef<unsigned> changed_units,
    Choices& choices,
    std::vector<Obligation>& violated) {
    switch (event.kind) {
        case EventKind::kThreadInit: Reset(); return;
        case EventKind::kConfigure:
            for (const auto& [field, argument] : llvm::zip_equal(event.fields, arguments)) {
                if (field.number) {
                    current_[*field.number] = argument;
                }
            }
            return;
        case EventKind::kInit: Initialize(event, arguments, violated); return;
        case EventKind::kExecute:
            RequireSeated(event, arguments, violated);
            units_[event.unit].is_live = true;
            return;
        case EventKind::kUninit:
            RequireSeated(event, arguments, violated);
            units_[event.unit].is_live = false;
            units_[event.unit].duty.reset();
            return;
        case EventKind::kUnsupported:
            for (const auto unit : event.units) {
                if (MayChange(unit)) {
                    HavocUnit(unit, choices);
                }
            }
            return;
        case EventKind::kForgetRegisters:
            if (!IsCovered()) {
                HavocRegisters(choices);
            }
            return;
        case EventKind::kOpen:
        case EventKind::kUse:
        case EventKind::kCover:
        case EventKind::kClose:
        case EventKind::kDrop: ApplyToWindow(event, arguments, violated); return;
        case EventKind::kUseRegisters:
        case EventKind::kLoadRegisters:
            if (!IsCovered()) {
                ApplyToRegisters(event, arguments, violated);
            }
            return;
        case EventKind::kSilentPush: ++silent_; return;
        case EventKind::kSilentPop: --silent_; return;
        case EventKind::kContractPush: scopes_.emplace_back(changed_units.begin(), changed_units.end()); return;
        case EventKind::kContractPop: LeaveContract(choices); return;
        case EventKind::kAssertion:
            if (arguments[0] == 0) {
                violated.push_back({Rule::kAssertion, 0, 0});
            }
            return;
        case EventKind::kExit: RequireFinished(violated); return;
    }
}

}  // namespace tt::lint::reference
