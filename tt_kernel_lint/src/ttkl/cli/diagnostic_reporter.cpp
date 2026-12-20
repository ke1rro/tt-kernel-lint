#include "ttkl/cli/diagnostic_reporter.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/check/check.hpp"
#include "ttkl/check/check_registry.hpp"
#include "ttkl/source_position.hpp"

namespace tt::lint {
namespace {

constexpr std::int64_t kJsonSchemaVersion{1};
constexpr llvm::StringRef kSarifSchemaUri{"https://json.schemastore.org/sarif-2.1.0.json"};
constexpr llvm::StringRef kSarifVersion{"2.1.0"};
constexpr llvm::StringRef kToolName{"ttkl"};

[[nodiscard]] constexpr bool MeetsMinConfidence(FindingConfidence actual, FindingConfidence minimum) noexcept {
    return minimum == FindingConfidence::kPossible || actual == FindingConfidence::kDefinite;
}

void WriteColored(llvm::raw_ostream& out, llvm::raw_ostream::Colors color, bool bold, std::string_view text) {
    if (out.has_colors()) {
        out.changeColor(color, bold);
        out << text;
        out.resetColor();
    } else {
        out << text;
    }
}

void WriteLocationJson(llvm::json::OStream& json, const SourcePosition& position) {
    json.object([&]() {
        json.attribute("file", position.file);
        json.attribute("line", static_cast<std::int64_t>(position.line));
        json.attribute("column", static_cast<std::int64_t>(position.column));
    });
}

[[nodiscard]] std::string PercentEncodePath(std::string_view path) {
    static constexpr std::string_view kHexDigits{"0123456789ABCDEF"};
    std::string encoded;
    encoded.reserve(path.size());
    for (const char ch : path) {
        const auto byte{static_cast<unsigned char>(ch)};
        const bool is_unreserved{
            (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || (byte >= '0' && byte <= '9') ||
            byte == '-' || byte == '.' || byte == '_' || byte == '~' || byte == '/' || byte == ':'};
        if (is_unreserved) {
            encoded.push_back(ch);
        } else {
            encoded.push_back('%');
            encoded.push_back(kHexDigits[(byte >> 4U) & 0x0FU]);
            encoded.push_back(kHexDigits[byte & 0x0FU]);
        }
    }
    return encoded;
}

[[nodiscard]] std::string FormatSarifUri(std::string_view file) {
    std::string normalized{file};
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    std::string encoded{PercentEncodePath(normalized)};
    if (llvm::sys::path::is_absolute(file)) {
        if (!encoded.empty() && encoded.front() == '/') {
            return "file://" + encoded;
        }
        return "file:///" + encoded;
    }
    return encoded;
}

void WritePhysicalLocationSarif(llvm::json::OStream& json, const SourcePosition& position) {
    json.object([&]() {
        json.attributeObject("artifactLocation", [&]() { json.attribute("uri", FormatSarifUri(position.file)); });
        if (position.line > 0 || position.column > 0) {
            json.attributeObject("region", [&]() {
                if (position.line > 0) {
                    json.attribute("startLine", static_cast<std::int64_t>(position.line));
                }
                if (position.column > 0) {
                    json.attribute("startColumn", static_cast<std::int64_t>(position.column));
                }
            });
        }
    });
}

}  // namespace

DiagnosticReporter::DiagnosticReporter(GlobList warnings_as_errors, FindingConfidence min_confidence) :
    warnings_as_errors_(std::move(warnings_as_errors)), min_confidence_(min_confidence) {}

void DiagnosticReporter::Add(Diagnostic diagnostic, std::string context_label) {
    if (!MeetsMinConfidence(diagnostic.confidence, min_confidence_)) {
        return;
    }
    std::set<std::string>& contexts{entries_[std::move(diagnostic)]};
    if (!context_label.empty()) {
        contexts.insert(std::move(context_label));
    }
}

std::vector<ReportedDiagnostic> DiagnosticReporter::Finalize() const {
    std::vector<ReportedDiagnostic> result;
    result.reserve(entries_.size());
    for (const auto& [diagnostic, contexts] : entries_) {
        const DiagnosticLevel level{
            warnings_as_errors_.Contains(diagnostic.check_name) ? DiagnosticLevel::kError : DiagnosticLevel::kWarning};
        result.push_back(
            ReportedDiagnostic{diagnostic, level, std::vector<std::string>{contexts.begin(), contexts.end()}});
    }

    std::sort(result.begin(), result.end(), [](const ReportedDiagnostic& left, const ReportedDiagnostic& right) {
        return std::tie(
                   left.diagnostic.location,
                   left.diagnostic.check_name,
                   left.diagnostic.message,
                   left.diagnostic.confidence,
                   left.diagnostic.notes) <
               std::tie(
                   right.diagnostic.location,
                   right.diagnostic.check_name,
                   right.diagnostic.message,
                   right.diagnostic.confidence,
                   right.diagnostic.notes);
    });
    return result;
}

void RenderText(std::span<const ReportedDiagnostic> diagnostics, llvm::raw_ostream& out) {
    for (const ReportedDiagnostic& item : diagnostics) {
        const Diagnostic& diag{item.diagnostic};
        const std::string location{diag.location.Format()};
        WriteColored(out, llvm::raw_ostream::SAVEDCOLOR, /*bold=*/true, location + ": ");

        const llvm::raw_ostream::Colors level_color{
            item.level == DiagnosticLevel::kError ? llvm::raw_ostream::RED : llvm::raw_ostream::MAGENTA};
        WriteColored(out, level_color, /*bold=*/true, std::string{DiagnosticLevelName(item.level)} + ": ");
        out << diag.message << " [" << diag.check_name << "]\n";

        if (!item.contexts.empty()) {
            out << "  contexts: " << llvm::join(item.contexts, ", ") << "\n";
        }

        for (const DiagnosticNote& note : diag.notes) {
            if (note.location && !note.location->empty()) {
                WriteColored(out, llvm::raw_ostream::SAVEDCOLOR, /*bold=*/true, note.location->Format() + ": ");
            }
            WriteColored(out, llvm::raw_ostream::CYAN, /*bold=*/true, "note: ");
            out << note.message << "\n";
        }
    }
}

void RenderJson(std::span<const ReportedDiagnostic> diagnostics, const RunSummary& summary, llvm::raw_ostream& out) {
    llvm::json::OStream json{out, /*IndentSize=*/2};
    json.object([&]() {
        json.attribute("version", kJsonSchemaVersion);
        json.attributeArray("diagnostics", [&]() {
            for (const ReportedDiagnostic& item : diagnostics) {
                const Diagnostic& diag{item.diagnostic};
                json.object([&]() {
                    json.attribute("check", diag.check_name);
                    json.attribute("level", llvm::StringRef{DiagnosticLevelName(item.level)});
                    json.attribute("confidence", llvm::StringRef{FindingConfidenceName(diag.confidence)});
                    json.attributeBegin("location");
                    WriteLocationJson(json, diag.location);
                    json.attributeEnd();
                    json.attribute("message", diag.message);
                    json.attributeArray("contexts", [&]() {
                        for (const std::string& context : item.contexts) {
                            json.value(context);
                        }
                    });
                    json.attributeArray("notes", [&]() {
                        for (const DiagnosticNote& note : diag.notes) {
                            json.object([&]() {
                                json.attributeBegin("location");
                                if (note.location && !note.location->empty()) {
                                    WriteLocationJson(json, *note.location);
                                } else {
                                    json.value(nullptr);
                                }
                                json.attributeEnd();
                                json.attribute("message", note.message);
                            });
                        }
                    });
                });
            }
        });
        json.attributeObject("summary", [&]() {
            json.attribute("contexts", static_cast<std::int64_t>(summary.contexts));
            json.attribute("analyzed", static_cast<std::int64_t>(summary.analyzed));
            json.attribute("skipped_commands", static_cast<std::int64_t>(summary.skipped_commands));
            json.attribute("failed", static_cast<std::int64_t>(summary.failed));
            json.attribute("warnings", static_cast<std::int64_t>(summary.warnings));
            json.attribute("errors", static_cast<std::int64_t>(summary.errors));
        });
    });
    out << "\n";
}

void RenderSarif(
    std::span<const ReportedDiagnostic> diagnostics, std::span<const CheckInfo> rules, llvm::raw_ostream& out) {
    struct RuleEntry {
        std::string id;
        std::string description;
    };

    std::vector<RuleEntry> emitted_rules;
    std::map<std::string, std::size_t, std::less<>> rule_indices;
    for (const CheckInfo& rule : rules) {
        if (rule_indices.try_emplace(std::string{rule.name}, emitted_rules.size()).second) {
            emitted_rules.push_back(RuleEntry{std::string{rule.name}, std::string{rule.description}});
        }
    }
    for (const ReportedDiagnostic& item : diagnostics) {
        if (rule_indices.try_emplace(item.diagnostic.check_name, emitted_rules.size()).second) {
            emitted_rules.push_back(RuleEntry{item.diagnostic.check_name, {}});
        }
    }

    llvm::json::OStream json{out, /*IndentSize=*/2};
    json.object([&]() {
        json.attribute("$schema", kSarifSchemaUri);
        json.attribute("version", kSarifVersion);
        json.attributeArray("runs", [&]() {
            json.object([&]() {
                json.attributeObject("tool", [&]() {
                    json.attributeObject("driver", [&]() {
                        json.attribute("name", kToolName);
                        json.attributeArray("rules", [&]() {
                            for (const RuleEntry& rule : emitted_rules) {
                                json.object([&]() {
                                    json.attribute("id", rule.id);
                                    if (!rule.description.empty()) {
                                        json.attributeObject(
                                            "shortDescription", [&]() { json.attribute("text", rule.description); });
                                    }
                                });
                            }
                        });
                    });
                });
                json.attributeArray("results", [&]() {
                    for (const ReportedDiagnostic& item : diagnostics) {
                        const Diagnostic& diag{item.diagnostic};
                        const std::size_t rule_index{rule_indices.at(diag.check_name)};

                        std::string message_text{diag.message};
                        std::vector<const DiagnosticNote*> located_notes;
                        for (const DiagnosticNote& note : diag.notes) {
                            if (note.location && !note.location->empty()) {
                                located_notes.push_back(&note);
                            } else {
                                message_text += "\nnote: " + note.message;
                            }
                        }

                        json.object([&]() {
                            json.attribute("ruleId", diag.check_name);
                            json.attribute("ruleIndex", static_cast<std::int64_t>(rule_index));
                            json.attribute("level", llvm::StringRef{DiagnosticLevelName(item.level)});
                            json.attributeObject("message", [&]() { json.attribute("text", message_text); });
                            if (!diag.location.empty()) {
                                json.attributeArray("locations", [&]() {
                                    json.object([&]() {
                                        json.attributeBegin("physicalLocation");
                                        WritePhysicalLocationSarif(json, diag.location);
                                        json.attributeEnd();
                                    });
                                });
                            }
                            if (!located_notes.empty()) {
                                json.attributeArray("relatedLocations", [&]() {
                                    std::int64_t next_id{1};
                                    for (const DiagnosticNote* note : located_notes) {
                                        json.object([&]() {
                                            json.attribute("id", next_id++);
                                            json.attributeBegin("physicalLocation");
                                            WritePhysicalLocationSarif(json, *note->location);
                                            json.attributeEnd();
                                            json.attributeObject(
                                                "message", [&]() { json.attribute("text", note->message); });
                                        });
                                    }
                                });
                            }
                            json.attributeObject("properties", [&]() {
                                json.attribute("confidence", llvm::StringRef{FindingConfidenceName(diag.confidence)});
                                json.attributeArray("contexts", [&]() {
                                    for (const std::string& context : item.contexts) {
                                        json.value(context);
                                    }
                                });
                            });
                        });
                    }
                });
            });
        });
    });
    out << "\n";
}

}  // namespace tt::lint
