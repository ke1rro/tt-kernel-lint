#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace probe {

struct Reports {
    int seated{0};
    int field{0};
    int drift{0};
};

Reports reports{};

void Record(const std::string_view message) {
    reports.seated += message.find("operation assertion") != std::string_view::npos ? 1 : 0;
    reports.field += message.find("state assertion") != std::string_view::npos ? 1 : 0;
    reports.drift += message.find("drift assertion") != std::string_view::npos ? 1 : 0;
}

}  // namespace probe

namespace std {
inline void san_no_abort() {}
inline int san_record(const char* const message, FILE* const) {
    probe::Record(message);
    return 0;
}
}  // namespace std

#define abort san_no_abort
#define fputs san_record
#include "sanitizer/impl.h"
#undef abort
#undef fputs

namespace {

using namespace llk::san;
using Unary = OperationUnpackUnary;
using Binary = OperationUnpackBinary;
using Unpack = Operand<Exu::Unpack>;
using FirstParameter = Unary::BroadcastType;
using SecondParameter = Unary::AccumulateToDest;
using FirstOperand = Unpack::InputFormatA;
using SecondOperand = Unpack::OutputFormatA;
using Discard = StateDiscard<std::uint32_t>;

constexpr Thread kThread{Thread::TRISC0};
constexpr char kDiscarded{'-'};
constexpr std::uint32_t kDiscardedValue{7};
constexpr std::string_view kArguments{"-12"};
constexpr std::array<char, 3> kStatusNames{'U', 'I', 'X'};
constexpr std::array<std::string_view, 5> kFixedEvents{"silent+", "silent-", "initB", "execB", "uninitB"};

template <typename Field, typename Fields>
[[nodiscard]] constexpr char Show(const Fields& fields) {
    return fields.template knows<Field>() ? static_cast<char>('0' + fields.template get<Field>()) : '?';
}

[[nodiscard]] constexpr bool IsSilent(const State& state) { return state.unpack.context.silent_depth > 0; }

[[nodiscard]] std::string OperationKey(const State& state) {
    const auto& specific{state.unpack.operation.specific};
    if (const auto* const unary{std::get_if<Unary::Struct>(&specific)}) {
        return {'A', Show<FirstParameter>(*unary), Show<SecondParameter>(*unary)};
    }
    return std::holds_alternative<Binary::Struct>(specific) ? "B??" : "-??";
}

[[nodiscard]] std::string Key(const State& state) {
    const auto& operation{state.unpack.operation};
    const std::string operands{
        Show<FirstOperand>(operation.snapshot),
        Show<SecondOperand>(operation.snapshot),
        Show<FirstOperand>(state.unpack.operand),
        Show<SecondOperand>(state.unpack.operand)};
    return kStatusNames.at(static_cast<std::size_t>(operation.status)) + OperationKey(state) + operands +
           (IsSilent(state) ? 's' : 'l');
}

template <typename Field, typename Continuation>
constexpr void WithArgument(const char argument, const Continuation& next) {
    if (argument == kDiscarded) {
        next(Discard{kDiscardedValue});
    } else {
        next(StateVal<Field>{static_cast<std::uint32_t>(argument - '0')});
    }
}

[[nodiscard]] bool StepFixed(State& state, const std::string_view event) {
    if (event == "silent+") {
        detail::exu_silent_push<Exu::Unpack, kThread>(state);
    } else if (event == "silent-") {
        detail::exu_silent_pop<Exu::Unpack, kThread>(state);
    } else if (event == "initB") {
        detail::init<Binary, kThread>(state);
    } else if (event == "execB") {
        detail::execute<Binary, kThread>(state);
    } else if (event == "uninitB") {
        detail::uninit<Binary, kThread>(state);
    } else {
        return false;
    }
    return true;
}

void StepConfigure(State& state, const std::string_view arguments) {
    WithArgument<FirstOperand>(arguments[0], [&](const auto first) {
        WithArgument<SecondOperand>(
            arguments[1], [&](const auto second) { detail::reconfigure<kThread>(state, first, second); });
    });
}

template <typename Continuation>
constexpr void WithUnaryArguments(const std::string_view arguments, const Continuation& next) {
    WithArgument<FirstParameter>(arguments[0], [&](const auto first) {
        WithArgument<SecondParameter>(arguments[1], [&](const auto second) {
            WithArgument<FirstOperand>(arguments[2], [&](const auto third) {
                WithArgument<SecondOperand>(
                    arguments[3], [&](const auto fourth) { next(first, second, third, fourth); });
            });
        });
    });
}

void Step(State& state, const std::string_view event) {
    if (StepFixed(state, event)) {
        return;
    }
    const std::string_view arguments{event.substr(2)};
    switch (event[0]) {
        case 'c': StepConfigure(state, arguments); break;
        case 'i':
            WithUnaryArguments(
                arguments, [&](const auto... values) { detail::init<Unary, kThread>(state, values...); });
            break;
        case 'x':
            WithUnaryArguments(
                arguments, [&](const auto... values) { detail::execute<Unary, kThread>(state, values...); });
            break;
        default:
            WithUnaryArguments(
                arguments, [&](const auto... values) { detail::uninit<Unary, kThread>(state, values...); });
            break;
    }
}

[[nodiscard]] std::vector<std::string> MakeEvents() {
    std::vector<std::string> events{kFixedEvents.begin(), kFixedEvents.end()};
    for (const char first : kArguments) {
        for (const char second : kArguments) {
            events.push_back(std::string{"c:"} + first + second);
        }
    }
    for (const std::string_view kind : {"i:", "x:", "u:"}) {
        for (const char first : kArguments) {
            for (const char second : kArguments) {
                for (const char third : kArguments) {
                    for (const char fourth : kArguments) {
                        events.push_back(std::string{kind} + first + second + third + fourth);
                    }
                }
            }
        }
    }
    return events;
}

[[nodiscard]] bool IsApplicable(const State& state, const std::string_view event) {
    return !(event == "silent+" && IsSilent(state)) && !(event == "silent-" && !IsSilent(state));
}

void PrintTransitionTable(const State& initial, const std::vector<std::string>& events) {
    std::map<std::string, State> seen{{Key(initial), initial}};
    std::deque<std::string> queue{Key(initial)};
    while (!queue.empty()) {
        const std::string key{queue.front()};
        queue.pop_front();
        const State state{seen.at(key)};
        for (const std::string& event : events) {
            if (!IsApplicable(state, event)) {
                continue;
            }
            State next{state};
            probe::reports = {};
            Step(next, event);
            const std::string next_key{Key(next)};
            const probe::Reports reports{probe::reports};
            std::printf(
                "%s\t%s\t%d\t%d\t%d\t%s\n",
                key.c_str(),
                event.c_str(),
                reports.seated,
                reports.field,
                reports.drift,
                next_key.c_str());
            if (seen.emplace(next_key, next).second) {
                queue.push_back(next_key);
            }
        }
    }
}

}  // namespace

int main() {
    State initial{};
    detail::exu_init<Exu::Unpack, kThread>(initial);
    PrintTransitionTable(initial, MakeEvents());
}
