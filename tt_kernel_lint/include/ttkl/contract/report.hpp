#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "llvm/Support/raw_ostream.h"

#include "ttkl/compilation_ctx.hpp"
#include "ttkl/contract/hardware_effect.hpp"

namespace tt::lint::contract {

/** The groups of requirements that get a verdict of their own. */
enum class Property : std::uint8_t {
    /** Operations are initialized, configured for their operands and torn down. */
    kConfiguration,
    /** Tiles of the destination register and of circular buffers are used while the thread holds them. */
    kWindows,
    /** SFPU constants and replay slots hold what the operation that relies on them loaded. */
    kSharedRegisters,
    /** Assertions of the library hold. */
    kAssertions,
};
inline constexpr std::size_t kProperties{4};

/** Result for a property or a thread, from best to worst. */
enum class Verdict : std::uint8_t {
    /** Every requirement holds in every state, provided that the contracts describe the library correctly. */
    kSatisfied,
    /**
     * Every requirement that the thread determines by itself holds. An assertion of the library, or the number of tiles
     * that the thread needs or holds, depends on data that the thread receives, and the analysis cannot tell whether
     * the requirement holds. This includes an assertion that fails for some content of a register that the thread reads
     * back.
     */
    kConditional,
    /** Every checked requirement holds, but the analysis does not account for some code of the thread. */
    kIncomplete,
    /** The analysis cannot decide some requirement. */
    kUndecided,
    /** Some requirement is violated on some, but not all, paths that reach it. The path may not be feasible. */
    kPossibleViolation,
    /** Some requirement is violated whenever the thread reaches it. */
    kViolation,
};

inline constexpr std::size_t kMaxRelatedEvents{8};

/** Stable names for machine-readable output. */
[[nodiscard]] std::string_view ArchitectureName(Architecture architecture);
[[nodiscard]] std::string_view PropertyName(Property property);
[[nodiscard]] std::string_view VerdictName(Verdict verdict);

struct SourceFrame {
    std::string function;
    std::string file;
    unsigned line{0};
    unsigned column{0};
    friend auto operator<=>(const SourceFrame&, const SourceFrame&) = default;
};

/** Another event that a finding depends on. */
struct RelatedEvent {
    std::string message;
    /** Inlined calls that lead to the event, innermost first. */
    std::vector<SourceFrame> stack;
    std::size_t kernel_frame{0};
};

/** One requirement that is not satisfied. */
struct Finding {
    /** Stable identifier of the kind of defect, for example `operation-not-initialized`. */
    std::string id;
    Property property{};
    Verdict verdict{};
    /**
     * `violated-on-all-states`, `violated-on-some-states`, `violated-in-last-iteration`, `undecided` or
     * `depends-on-input`.
     */
    std::string detail;
    /** The kind of event that carries the requirement. */
    std::string event;
    /** Operation that the event belongs to, or empty. */
    std::string operation;
    std::string clause;
    /** State variable, and the values that the requirement compares. */
    std::string slot;
    std::string expected;
    std::string actual;
    std::string message;
    /** Inlined calls that lead to the event, innermost first. */
    std::vector<SourceFrame> stack;
    /** Index in `stack` of the innermost call outside the TT-Metal library. */
    std::size_t kernel_frame{0};
    /** Events that can change the state variable before this one. At most kMaxRelatedEvents, nearest ones first. */
    std::vector<RelatedEvent> related;
    /** Branch outcomes under which the finding was made. */
    std::vector<std::string> path;
    /** Every requirement that fails, and every one that is undecided, at the same event. */
    std::vector<std::string> failed;
    std::vector<std::string> unknown;
    /** For assertions: the condition and the message in the source of the library. */
    std::string condition;
    std::string explanation;
    /** For assertions and windows: names of the data that the thread receives and that the requirement depends on. */
    std::vector<std::string> inputs;
};

/** Code of the thread that the verdicts do not account for. */
struct UncoveredCode {
    /** Stable identifier of the reason, for example `uncovered-write`. */
    std::string id;
    std::string message;
    std::vector<SourceFrame> stack;
    std::size_t kernel_frame{0};
};

/** Numbers that describe the size of an analysis and how it went. */
struct AnalysisCost {
    std::size_t blocks{0};
    std::size_t transfers{0};
    std::size_t max_partitions{0};
    std::size_t joined_blocks{0};
    double attach_seconds{0};
    double parse_seconds{0};
    double optimize_seconds{0};
    double solve_seconds{0};
};

/** Everything that the checker says about one JIT compilation context. */
struct ThreadReport {
    KernelId kernel;
    Architecture architecture{};
    std::array<Verdict, kProperties> properties{};
    std::vector<Finding> findings;
    std::vector<UncoveredCode> uncovered;
    /** Events with requirements that hold, that a silent zone hides, and that no state reaches. */
    std::size_t satisfied{0};
    std::size_t silenced{0};
    std::size_t unreached{0};
    AnalysisCost cost;

    /** The worst verdict of all properties. */
    [[nodiscard]] Verdict Overall() const;
};

/**
 * Writes findings as `file:line:column: ...` lines, followed by a summary of the thread.
 *
 * Findings with the same message and the same origin are printed once, with the other places below. Conditional
 * assertions of the library are only counted. PrintJson() keeps all of them.
 */
void PrintText(const ThreadReport& report, llvm::raw_ostream& stream);

/** Writes the report as one JSON object on one line. */
void PrintJson(const ThreadReport& report, llvm::raw_ostream& stream);

}  // namespace tt::lint::contract
