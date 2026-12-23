#include <array>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#define COMPILE_FOR_TRISC 1
#include "ttc/monitor.hpp"

#include "../static/domain.hpp"

namespace {

using llk::san::Exu;
using llk::san::Operand;
using ttc::AbstractValue;
using ttc::Bank;
using ttc::Hook;
using ttc::HookKind;
using ttc::Truth;

template <class... Fs>
struct Fields {};

struct Shape {
    std::uint8_t unit;
    bool needs_teardown;
    std::vector<ttc::Slot> own;
    std::vector<ttc::Slot> operands;
};

template <Exu E>
ttc::UnitFields AllOperands() {
    using Layout = ttc::monitor::Layout<E>;
    ttc::UnitFields fields{static_cast<std::uint8_t>(E), {}};
    for (std::uint32_t i{Layout::kOperand}; i < Layout::kSnapshot; ++i) {
        fields.operands.push_back(static_cast<std::uint16_t>(i));
    }
    return fields;
}

template <Exu E, std::uint32_t I>
constexpr std::uint16_t IndexOf(ttc::monitor::Slot<E, I>) {
    return I;
}

template <class Op, class... Gs, class... Fs>
Shape Describe(Fields<Gs...>, Fields<Fs...>) {
    constexpr auto kUnit{static_cast<std::uint8_t>(Op::exu())};
    return {
        kUnit,
        Op::hoistable() == llk::san::Hoistable::No,
        {ttc::Slot{kUnit, Bank::kRecord, IndexOf(ttc::monitor::FieldSlot<Gs>())}...},
        {ttc::Slot{kUnit, Bank::kOperand, IndexOf(ttc::monitor::FieldSlot<Fs>())}...}};
}

const std::array<Shape, 7>& Shapes() {
    using namespace llk::san;
    using Unpack = Operand<Exu::Unpack>;
    using Packer = Operand<Exu::Pack>;
    using Datacopy = OperationFpuEltwiseUnaryDatacopy;
    using A = Fields<Unpack::InputFormatA, Unpack::OutputFormatA>;
    using B = Fields<Unpack::InputFormatB, Unpack::FaceHeightB>;
    using P = Fields<Packer::OutputFormat, Packer::NumFaces>;
    using M = Fields<Operand<Exu::Fpu>::Format>;
    static const std::array<Shape, 7> kShapes{
        Describe<OperationUnpackUnary>(Fields<OperationUnpackUnary::BroadcastType>{}, A{}),
        Describe<OperationUnpackBinary>(
            Fields<OperationUnpackBinary::BroadcastType, OperationUnpackBinary::Transpose>{}, B{}),
        Describe<OperationUnpackTilize>(Fields<OperationUnpackTilize::BlockCtDim>{}, A{}),
        Describe<Datacopy>(Fields<Datacopy::DataCopyType, Datacopy::NumFaces>{}, M{}),
        Describe<OperationFpuReduce>(Fields<OperationFpuReduce::PoolType>{}, M{}),
        Describe<OperationPack>(Fields<OperationPack::NumTiles>{}, P{}),
        Describe<OperationPackUntilize>(Fields<OperationPackUntilize::BlockCtDim>{}, P{})};
    return kShapes;
}

ttc::UnitFields OperandsOf(const std::uint8_t unit) {
    switch (static_cast<Exu>(unit)) {
        case Exu::Unpack: return AllOperands<Exu::Unpack>();
        case Exu::Fpu: return AllOperands<Exu::Fpu>();
        case Exu::Sfpu: return AllOperands<Exu::Sfpu>();
        default: return AllOperands<Exu::Pack>();
    }
}

Hook Decode(const std::string& name, const std::uint32_t id) {
    Hook hook;
    const auto add{[&](const std::vector<ttc::Slot>& slots) {
        for (const auto slot : slots) {
            hook.arguments.push_back({slot, nullptr});
        }
    }};
    if (name == "configure") {
        add({Shapes()[0].operands.front()});
        return hook;
    }
    if (name == "unsupported" || name == "exit") {
        hook.kind = name == "exit" ? HookKind::kExit : HookKind::kUnsupported;
        hook.units = {
            OperandsOf(static_cast<std::uint8_t>(Exu::Fpu)), OperandsOf(static_cast<std::uint8_t>(Exu::Sfpu))};
        return hook;
    }
    static const std::map<std::string, HookKind> kWindows{
        {"open", HookKind::kWindowOpen},
        {"use", HookKind::kWindowUse},
        {"close", HookKind::kWindowClose},
        {"drop", HookKind::kWindowDrop},
        {"cover", HookKind::kWindowCover}};
    if (const auto window{kWindows.find(name)}; window != kWindows.end()) {
        hook.kind = window->second;
        hook.window = static_cast<std::uint16_t>(id);
        return hook;
    }
    const Shape& shape{Shapes().at(id)};
    if (name == "reconfigure") {
        hook.kind = HookKind::kReconfigure;
        add(shape.operands);
        return hook;
    }
    hook.kind = name.starts_with("init") ? HookKind::kInit
                                         : (name.starts_with("execute") ? HookKind::kExecute : HookKind::kUninit);
    hook.operation = static_cast<std::uint16_t>(id + 1);
    hook.needs_teardown = shape.needs_teardown;
    hook.units = {OperandsOf(shape.unit)};
    for (const auto slot : shape.own) {
        hook.records.push_back(slot.field);
    }
    if (hook.kind != HookKind::kUninit && !name.ends_with("-bare")) {
        add(shape.own);
        if (!name.ends_with("-operation-only")) {
            add(shape.operands);
        }
    }
    return hook;
}

class NoOracle final : public ttc::ComparisonOracle {
public:
    [[nodiscard]] Truth Less(AbstractValue, AbstractValue) const override { return Truth::kUnknown; }
    [[nodiscard]] bool ReachesInLastIteration(AbstractValue, AbstractValue) const override { return false; }
};

struct Counts {
    std::uint64_t steps;
    std::uint64_t violated;
    std::uint64_t decided;
    std::uint64_t wrong;
};

}  // namespace

int main(const int argc, const char* const* const argv) {
    const bool is_abstract{argc > 1 && std::string{argv[1]} == "abstract"};
    std::mt19937 generator{7};
    const auto one_in{[&](const std::uint32_t n) {
        return is_abstract && std::uniform_int_distribution<std::uint32_t>{1, n}(generator) == 1;
    }};
    const NoOracle oracle;
    ttc::PropertyState state;
    ttc::PropertyState other;
    Counts counts{};
    std::string last_seed;
    for (std::string line; std::getline(std::cin, line);) {
        std::istringstream words{line};
        std::string position;
        std::string name;
        std::uint32_t id{0};
        words >> position >> name >> id;
        const std::string seed{position.substr(0, position.find('.'))};
        if (seed != last_seed) {
            other = state;
            state = {};
            last_seed = seed;
        }
        const Hook hook{Decode(name, id)};
        const bool is_window{name == "open" || name == "use" || name == "close" || name == "drop" || name == "cover"};
        std::vector<AbstractValue> values;
        std::optional<std::uint32_t> clause;
        for (std::string word; words >> word;) {
            if (word == "llk::san") {
                words >> word;
                clause = static_cast<std::uint32_t>(std::stoul(word.substr(word.find('=') + 1)));
                break;
            }
            const auto bits{static_cast<std::uint32_t>(std::stoul(word))};
            const bool is_instance{is_window && values.empty()};
            if (is_window && !is_instance && bits != 0 && one_in(4)) {
                values.push_back(AbstractValue::AtLeast(1 + static_cast<std::uint32_t>(generator() % bits)));
            } else {
                values.push_back(
                    one_in(is_instance ? 40 : 6) ? AbstractValue::Unknown() : AbstractValue::Constant(bits));
            }
        }
        if (one_in(25)) {
            state.Join(other);
        }
        std::vector<ttc::Requirement> requirements;
        ttc::ApplyHook(hook, values, oracle, state, &requirements);
        const ttc::Requirement* violated{nullptr};
        bool is_decided{true};
        for (const auto& requirement : requirements) {
            if (requirement.truth == Truth::kFalse && violated == nullptr) {
                violated = &requirement;
            }
            is_decided &= requirement.truth != Truth::kUnknown;
        }
        const bool is_wrong{
            violated != nullptr
                ? !clause.has_value() || (!is_abstract && static_cast<std::uint32_t>(violated->clause) != *clause)
                : (is_decided || !is_abstract) && clause.has_value()};
        ++counts.steps;
        counts.violated += clause.has_value() ? 1 : 0;
        counts.decided += violated != nullptr || is_decided ? 1 : 0;
        if (is_wrong && counts.wrong++ < 5) {
            std::fprintf(stderr, "disagreement: %s\n", line.c_str());
        }
    }
    std::printf(
        "{\"mode\":\"%s\",\"steps\":%llu,\"violated\":%llu,\"decided\":%llu,\"wrong\":%llu}\n",
        is_abstract ? "abstract" : "exact",
        static_cast<unsigned long long>(counts.steps),
        static_cast<unsigned long long>(counts.violated),
        static_cast<unsigned long long>(counts.decided),
        static_cast<unsigned long long>(counts.wrong));
    return counts.wrong == 0 ? 0 : 1;
}
