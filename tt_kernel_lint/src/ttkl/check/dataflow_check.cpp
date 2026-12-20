#include "ttkl/check/dataflow_check.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FormatVariadic.h"

#include "ttkl/analysis/fact_space.hpp"
#include "ttkl/analysis/kernel_api_lowering.hpp"
#include "ttkl/analysis/program.hpp"
#include "ttkl/analysis/solver.hpp"
#include "ttkl/check/check.hpp"
#include "ttkl/check/checker.hpp"
#include "ttkl/kernel_api/common.hpp"
#include "ttkl/kernel_api/rule.hpp"
#include "ttkl/kernel_api/rules_db.hpp"
#include "ttkl/source_position.hpp"

namespace tt::lint {
namespace {

constexpr std::array<CheckInfo, 4> kDataflowChecks{{
    {"tt-exu-state", "API call made while an execution unit is uninitialized, in the wrong mode, or dirty"},
    {"tt-dst-lifecycle", "DST register used without acquire, or acquired/released out of order"},
    {"tt-dest-acc", "dest_acc mode mismatch or override not restored"},
    {"tt-kernel-exit", "Execution unit left dirty or resource still held when kernel returns"},
}};

[[nodiscard]] bool ParseUnsigned(std::string_view text, std::uint32_t& out) noexcept {
    if (text.empty()) {
        return false;
    }
    const char* begin{text.data()};
    const char* end{text.data() + text.size()};
    const auto [ptr, ec]{std::from_chars(begin, end, out)};
    return ec == std::errc{} && ptr == end;
}

[[nodiscard]] SourcePosition ParseAnchorPosition(std::string_view anchor) {
    if (anchor.empty() || anchor == "<invalid loc>" || anchor == "<invalid>") {
        return {};
    }
    const std::size_t second_colon{anchor.rfind(':')};
    if (second_colon == std::string_view::npos) {
        return SourcePosition{std::string{anchor}, 0, 0};
    }
    std::uint32_t column{0};
    if (!ParseUnsigned(anchor.substr(second_colon + 1), column)) {
        return SourcePosition{std::string{anchor}, 0, 0};
    }
    const std::size_t first_colon{anchor.rfind(':', second_colon - 1)};
    if (first_colon == std::string_view::npos) {
        return SourcePosition{std::string{anchor}, 0, 0};
    }
    std::uint32_t line{0};
    if (!ParseUnsigned(anchor.substr(first_colon + 1, second_colon - first_colon - 1), line)) {
        return SourcePosition{std::string{anchor}, 0, 0};
    }
    return SourcePosition{std::string{anchor.substr(0, first_colon)}, line, column};
}

[[nodiscard]] std::optional<ExuUnit> FindExuUnit(const ApiFactSchema& schema, AttributeId attribute) {
    for (std::size_t index{0}; index < kExuUnitCount; ++index) {
        const auto unit{static_cast<ExuUnit>(index)};
        if (schema.ExuAttribute(unit) == attribute) {
            return unit;
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<ResourceKind> FindResourceKind(const ApiFactSchema& schema, AttributeId attribute) {
    for (std::size_t index{0}; index < kResourceKindCount; ++index) {
        const auto resource{static_cast<ResourceKind>(index)};
        if (schema.ResourceAttribute(resource) == attribute) {
            return resource;
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::string_view ClassifyCheck(const ApiFactSchema& schema, EventId event, AttributeId attribute) {
    if (event == kKernelExit) {
        return "tt-kernel-exit";
    }
    if (const std::optional<ResourceKind> resource{FindResourceKind(schema, attribute)}) {
        if (*resource == ResourceKind::kDstMath || *resource == ResourceKind::kDstPack) {
            return "tt-dst-lifecycle";
        }
        if (*resource == ResourceKind::kDestAcc) {
            return "tt-dest-acc";
        }
    }
    return "tt-exu-state";
}

[[nodiscard]] std::string JoinQuoted(std::span<const std::string> values, std::string_view separator) {
    std::string out;
    for (std::size_t index{0}; index < values.size(); ++index) {
        if (index > 0) {
            out += separator;
        }
        out += "'";
        out += values[index];
        out += "'";
    }
    return out;
}

[[nodiscard]] std::vector<std::string> CollectStateNames(
    const FactSpace& space, const FactSet& facts, AttributeId attribute) {
    std::vector<std::string> names;
    for (const StateId state : space.States(facts, attribute)) {
        names.emplace_back(space.state_name(attribute, state));
    }
    return names;
}

[[nodiscard]] std::string FormatRequirement(
    const Instruction* instruction, std::optional<ExuUnit> exu, std::optional<ResourceKind> resource) {
    if (instruction != nullptr && exu) {
        for (const ExuTransition& transition : instruction->exu) {
            if (transition.unit != *exu || transition.require.empty()) {
                continue;
            }
            if (transition.require.size() == 1 && transition.require.front() == ExuModeId::kClean) {
                return "clean";
            }
            if (transition.require.size() == 1 && transition.require.front() == ExuModeId::kStarted) {
                return "started";
            }
            std::vector<std::string> modes;
            modes.reserve(transition.require.size());
            for (const ExuModeId mode : transition.require) {
                modes.emplace_back(ExuModeName(mode));
            }
            return JoinQuoted(modes, " or ");
        }
    }
    if (instruction != nullptr && resource) {
        for (const ResourceTransition& transition : instruction->resources) {
            if (transition.resource == *resource && transition.require != ResourceState::kNone) {
                return "'" + std::string{ToString(transition.require)} + "'";
            }
        }
    }
    return "in an accepted state";
}

[[nodiscard]] std::optional<std::string_view> FindOriginEventName(const Program& program, AnchorId origin) {
    for (const Procedure& procedure : program.procedures) {
        for (const Block& block : procedure.blocks) {
            for (const Node& node : block.nodes) {
                if (const auto* event = std::get_if<EventNode>(&node); event != nullptr && event->site == origin) {
                    if (event->event < program.events.size()) {
                        return program.events[event->event].name;
                    }
                }
            }
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<std::string_view> FindResourceTransitionHelper(
    ResourceKind resource, InstructionKind kind, ResourceState target_state, ThreadKind active_threads) {
    for (const Instruction& instruction : kInstructions) {
        if (instruction.kind != kind || instruction.deprecated || instruction.experimental ||
            !instruction.RunsOnThread(active_threads)) {
            continue;
        }
        for (const ResourceTransition& transition : instruction.resources) {
            if (transition.resource == resource && transition.set == target_state) {
                return instruction.name;
            }
        }
    }
    return std::nullopt;
}

[[nodiscard]] std::string FormatPrimaryMessage(
    const Finding& finding,
    const Program& program,
    const FactSpace& space,
    std::optional<ExuUnit> exu,
    std::optional<ResourceKind> resource,
    std::span<const std::string> rejected_names) {
    const std::string_view attr_name{space.attribute_name(finding.attribute)};
    const std::string_view verb{finding.severity == Severity::kDefinite ? "is" : "may be"};
    const std::string rejected{JoinQuoted(rejected_names, " or ")};

    if (finding.event == kKernelExit) {
        if (resource) {
            return llvm::formatv("'{0}' {1} still {2} when kernel returns", attr_name, verb, rejected).str();
        }
        return llvm::formatv("'{0}' {1} left in {2} when kernel returns", attr_name, verb, rejected).str();
    }

    const std::string_view operation{program.events.at(finding.event).name};
    const Instruction* instruction{FindInstruction(operation)};
    const std::string requirement{FormatRequirement(instruction, exu, resource)};
    return llvm::formatv(
               "'{0}' requires '{1}' to be {2}, but it {3} {4}", operation, attr_name, requirement, verb, rejected)
        .str();
}

void AppendSharedNotes(
    const Finding& finding,
    const Program& program,
    const ApiFactSchema& schema,
    std::optional<ExuUnit> exu,
    std::optional<ResourceKind> resource,
    std::span<const std::string> rejected_names,
    std::vector<DiagnosticNote>& notes) {
    const FactSpace& space{schema.space()};
    const std::string_view attr_name{space.attribute_name(finding.attribute)};
    std::vector<std::string_view> origin_events;

    for (const AnchorId origin : finding.origins) {
        const SourcePosition pos{
            origin < program.anchors.size() ? ParseAnchorPosition(program.anchors[origin]) : SourcePosition{}};
        const std::optional<SourcePosition> note_loc{pos.empty() ? std::nullopt : std::optional<SourcePosition>{pos}};
        if (const std::optional<std::string_view> origin_op{FindOriginEventName(program, origin)}) {
            origin_events.push_back(*origin_op);
            notes.push_back(
                DiagnosticNote{note_loc, llvm::formatv("'{0}' set '{1}' here", *origin_op, attr_name).str()});
        } else {
            notes.push_back(
                DiagnosticNote{note_loc, llvm::formatv("'{0}' reaches here from this call", attr_name).str()});
        }
    }

    if (finding.from_initial_state) {
        if (exu && IsComputeExu(*exu)) {
            notes.push_back(
                DiagnosticNote{
                    std::nullopt,
                    llvm::formatv(
                        "'{0}' can still be uninitialized from kernel entry; call 'compute_kernel_hw_startup' (or "
                        "another "
                        "startup API) first",
                        attr_name)
                        .str()});
        } else {
            notes.push_back(
                DiagnosticNote{
                    std::nullopt,
                    llvm::formatv("'{0}' can still be in its initial state from kernel entry", attr_name).str()});
        }
    }

    const bool has_dirty_rejected{
        std::any_of(rejected_names.begin(), rejected_names.end(), [](const std::string& state) {
            return state.find("[dirty]") != std::string::npos;
        })};
    if (has_dirty_rejected) {
        std::set<std::string> emitted_hints;
        for (const std::string_view origin_op : origin_events) {
            const Instruction* origin_inst{FindInstruction(origin_op)};
            if (origin_inst == nullptr || origin_inst->uninits.empty()) {
                continue;
            }
            const std::string_view uninit_name{InstructionAt(origin_inst->uninits.front()).name};
            std::string hint{
                llvm::formatv(
                    "call '{0}' after '{1}' to return '{2}' to a clean state", uninit_name, origin_op, attr_name)
                    .str()};
            if (emitted_hints.insert(hint).second) {
                notes.push_back(DiagnosticNote{std::nullopt, std::move(hint)});
            }
        }
    }

    if (resource) {
        const bool rejected_has_free{
            std::find(rejected_names.begin(), rejected_names.end(), "free") != rejected_names.end()};
        const bool rejected_has_held{
            std::find(rejected_names.begin(), rejected_names.end(), "held") != rejected_names.end()};
        if (finding.event != kKernelExit && rejected_has_free) {
            if (const std::optional<std::string_view> acquire{FindResourceTransitionHelper(
                    *resource, InstructionKind::kAcquire, ResourceState::kHeld, schema.active_threads())}) {
                notes.push_back(
                    DiagnosticNote{
                        std::nullopt,
                        llvm::formatv("acquire '{0}' first, e.g. with '{1}'", attr_name, *acquire).str()});
            }
        } else if (rejected_has_held) {
            if (const std::optional<std::string_view> release{FindResourceTransitionHelper(
                    *resource, InstructionKind::kRelease, ResourceState::kFree, schema.active_threads())}) {
                notes.push_back(
                    DiagnosticNote{
                        std::nullopt,
                        llvm::formatv("release '{0}' first, e.g. with '{1}'", attr_name, *release).str()});
            }
        }
    }
}

}  // namespace

std::vector<Diagnostic> FindingsToDiagnostics(const KernelAnalysis& analysis, const ApiFactSchema& schema) {
    const Program& program{analysis.program};
    const FactSpace& space{schema.space()};
    std::vector<Diagnostic> diagnostics;

    for (const Finding& finding : analysis.solution.findings) {
        const std::optional<ExuUnit> exu{FindExuUnit(schema, finding.attribute)};
        const std::optional<ResourceKind> resource{FindResourceKind(schema, finding.attribute)};
        const std::string_view check_name{ClassifyCheck(schema, finding.event, finding.attribute)};
        const FindingConfidence confidence{
            finding.severity == Severity::kDefinite ? FindingConfidence::kDefinite : FindingConfidence::kPossible};
        const std::vector<std::string> rejected_names{
            CollectStateNames(space, finding.rejected_states, finding.attribute)};
        const std::string message{FormatPrimaryMessage(finding, program, space, exu, resource, rejected_names)};

        std::vector<DiagnosticNote> shared_notes;
        AppendSharedNotes(finding, program, schema, exu, resource, rejected_names, shared_notes);

        for (const SiteKey& site : finding.sites) {
            const SourcePosition reported_pos{
                site.reported_site < program.anchors.size() ? ParseAnchorPosition(program.anchors[site.reported_site])
                                                            : SourcePosition{}};
            std::vector<DiagnosticNote> notes{shared_notes};
            if (site.site != site.reported_site && site.site < program.anchors.size()) {
                const SourcePosition sdk_pos{ParseAnchorPosition(program.anchors[site.site])};
                const std::string_view op_name{
                    finding.event == kKernelExit ? std::string_view{"kernel exit"}
                                                 : std::string_view{program.events.at(finding.event).name}};
                notes.push_back(
                    DiagnosticNote{
                        sdk_pos.empty() ? std::nullopt : std::optional<SourcePosition>{sdk_pos},
                        llvm::formatv("'{0}' is called here inside the TT-Metal implementation", op_name).str()});
            }
            diagnostics.push_back(
                Diagnostic{std::string{check_name}, reported_pos, message, confidence, std::move(notes)});
        }
    }

    return diagnostics;
}

std::span<const CheckInfo> DataflowCheck::Checks() const noexcept { return kDataflowChecks; }

llvm::Error DataflowCheck::Run(
    clang::ASTContext& ast, const CheckContext& context, std::vector<Diagnostic>& diagnostics) const {
    const ApiFactSchema* schema_ptr{nullptr};
    {
        const std::scoped_lock lock{lowering_mutex_};
        llvm::Expected<const ApiFactSchema&> schema{lowering_.SchemaFor(context.compilation.kernel().role)};
        if (!schema) {
            return schema.takeError();
        }
        schema_ptr = &*schema;
    }
    llvm::Expected<KernelAnalysis> analysis{AnalyzeKernel(ast, *schema_ptr)};
    if (!analysis) {
        return analysis.takeError();
    }
    std::vector<Diagnostic> converted{FindingsToDiagnostics(*analysis, *schema_ptr)};
    diagnostics.insert(
        diagnostics.end(), std::make_move_iterator(converted.begin()), std::make_move_iterator(converted.end()));
    return llvm::Error::success();
}

}  // namespace tt::lint
