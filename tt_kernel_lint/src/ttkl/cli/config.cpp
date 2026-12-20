#include "ttkl/cli/config.hpp"

#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/ErrorOr.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/YAMLTraits.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/check/check.hpp"
#include "ttkl/check/check_registry.hpp"
#include "ttkl/compilation_ctx.hpp"

namespace llvm::yaml {

template <>
struct ScalarEnumerationTraits<tt::lint::FindingConfidence> {
    static void enumeration(IO& io, tt::lint::FindingConfidence& value) {
        io.enumCase(value, "possible", tt::lint::FindingConfidence::kPossible);
        io.enumCase(value, "definite", tt::lint::FindingConfidence::kDefinite);
    }
};

template <>
struct ScalarEnumerationTraits<tt::lint::OutputFormat> {
    static void enumeration(IO& io, tt::lint::OutputFormat& value) {
        io.enumCase(value, "text", tt::lint::OutputFormat::kText);
        io.enumCase(value, "json", tt::lint::OutputFormat::kJson);
        io.enumCase(value, "sarif", tt::lint::OutputFormat::kSarif);
    }
};

template <>
struct MappingTraits<tt::lint::ConfigLayer> {
    static void mapping(IO& io, tt::lint::ConfigLayer& layer) {
        io.mapOptional("Checks", layer.checks);
        io.mapOptional("WarningsAsErrors", layer.warnings_as_errors);
        io.mapOptional("MinConfidence", layer.min_confidence);
        io.mapOptional("Format", layer.format);
        io.mapOptional("Quiet", layer.quiet);
        io.mapOptional("ShowClangWarnings", layer.show_clang_warnings);
        io.mapOptional("Jobs", layer.jobs);
    }
};

}  // namespace llvm::yaml

namespace tt::lint {

char UsageError::ID{0};

void UsageError::log(llvm::raw_ostream& os) const { os << message_; }

std::error_code UsageError::convertToErrorCode() const { return llvm::inconvertibleErrorCode(); }

namespace {

template <typename... Values>
[[nodiscard]] llvm::Error MakeUsageError(const char* format, Values&&... values) {
    return llvm::make_error<UsageError>(llvm::formatv(format, std::forward<Values>(values)...).str());
}

struct YamlErrorCollector {
    std::string source_name;
    std::string first_error;
};

void HandleYamlDiagnostic(const llvm::SMDiagnostic& diag, void* context) {
    auto* collector{static_cast<YamlErrorCollector*>(context)};
    if (collector == nullptr || !collector->first_error.empty()) {
        return;
    }
    llvm::raw_string_ostream stream{collector->first_error};
    stream << collector->source_name;
    if (diag.getLineNo() > 0) {
        stream << ":" << diag.getLineNo();
        if (diag.getColumnNo() >= 0) {
            stream << ":" << (diag.getColumnNo() + 1);
        }
    }
    stream << ": " << diag.getMessage();
}

[[nodiscard]] bool IsBlankOrCommentsOnly(llvm::StringRef text) {
    while (!text.empty()) {
        const auto [line, rest] = text.split('\n');
        const llvm::StringRef trimmed{line.trim()};
        if (!trimmed.empty() && !trimmed.starts_with("#") && trimmed != "---" && trimmed != "...") {
            return false;
        }
        text = rest;
    }
    return true;
}

void ApplyLayer(const ConfigLayer& layer, LintConfig& config) {
    if (layer.checks) {
        config.checks = *layer.checks;
    }
    if (layer.warnings_as_errors) {
        config.warnings_as_errors = *layer.warnings_as_errors;
    }
    if (layer.min_confidence) {
        config.min_confidence = *layer.min_confidence;
    }
    if (layer.format) {
        config.format = *layer.format;
    }
    if (layer.quiet) {
        config.quiet = *layer.quiet;
    }
    if (layer.show_clang_warnings) {
        config.show_clang_warnings = *layer.show_clang_warnings;
    }
    if (layer.jobs) {
        config.jobs = *layer.jobs;
    }
}

[[nodiscard]] llvm::Expected<ConfigLayer> LoadConfigFile(llvm::StringRef path, llvm::vfs::FileSystem& fs) {
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer{fs.getBufferForFile(path)};
    if (!buffer) {
        return MakeUsageError("cannot read config file '{0}': {1}", path, buffer.getError().message());
    }
    return ParseConfigYaml((*buffer)->getBuffer(), path);
}

}  // namespace

llvm::Expected<ConfigLayer> ParseConfigYaml(llvm::StringRef text, llvm::StringRef source_name) {
    if (IsBlankOrCommentsOnly(text)) {
        return ConfigLayer{};
    }

    YamlErrorCollector collector{source_name.str(), {}};
    llvm::yaml::Input input{text, nullptr, &HandleYamlDiagnostic, &collector};
    ConfigLayer layer;
    input >> layer;
    if (input.error()) {
        if (!collector.first_error.empty()) {
            return MakeUsageError("invalid config YAML: {0}", collector.first_error);
        }
        return MakeUsageError("invalid config YAML in '{0}'", source_name);
    }
    return layer;
}

std::optional<std::string> FindConfigFile(llvm::StringRef start_directory, llvm::vfs::FileSystem& fs) {
    if (start_directory.empty()) {
        return std::nullopt;
    }

    llvm::SmallString<256> current{start_directory};
    llvm::sys::path::remove_dots(current, /*remove_dot_dot=*/true);
    while (current.size() > 1 && llvm::sys::path::is_separator(current.back())) {
        current.pop_back();
    }

    while (!current.empty()) {
        llvm::SmallString<256> candidate{current};
        llvm::sys::path::append(candidate, kConfigFilename);
        if (llvm::ErrorOr<llvm::vfs::Status> status = fs.status(candidate); status && status->isRegularFile()) {
            return std::string{candidate};
        }
        const llvm::StringRef parent{llvm::sys::path::parent_path(current)};
        if (parent.empty() || parent == current.str()) {
            break;
        }
        current = llvm::SmallString<256>{parent};
    }
    return std::nullopt;
}

llvm::Expected<LintConfig> ResolveConfig(
    const CliOptions& cli,
    llvm::function_ref<std::optional<std::string>(llvm::StringRef)> getenv,
    llvm::vfs::FileSystem& fs,
    llvm::StringRef working_directory) {
    if (!cli.config_file.empty() && cli.no_config) {
        return MakeUsageError("cannot combine --config-file and --no-config");
    }
    if (!cli.jit_log.empty() && !cli.compile_commands.empty()) {
        return MakeUsageError("give at most one of --jit-log and -p/--compile-commands");
    }

    LintConfig config;

    std::optional<std::string> config_path;
    if (!cli.config_file.empty()) {
        config_path = cli.config_file;
    } else if (!cli.no_config) {
        config_path = FindConfigFile(working_directory, fs);
    }
    if (config_path) {
        llvm::Expected<ConfigLayer> yaml_layer{LoadConfigFile(*config_path, fs)};
        if (!yaml_layer) {
            return yaml_layer.takeError();
        }
        ApplyLayer(*yaml_layer, config);
        config.config_file = *config_path;
    }

    if (cli.jit_log.empty() && cli.compile_commands.empty()) {
        if (const std::optional<std::string> env_log{getenv(kInputLogEnvVar)}; env_log && !env_log->empty()) {
            config.jit_log = *env_log;
        }
    }

    if (!cli.jit_log.empty()) {
        config.jit_log = cli.jit_log;
    }
    if (!cli.compile_commands.empty()) {
        config.compile_commands = cli.compile_commands;
    }
    config.source_files = cli.source_files;
    config.kernel = cli.kernel;
    config.print_translation = cli.print_translation;
    config.ast_dump_filter = cli.ast_dump_filter;

    if (!cli.role.empty()) {
        const std::optional<ThreadRole> parsed_role{ParseThreadRole(cli.role)};
        if (!parsed_role) {
            return MakeUsageError("unknown role '{0}', expected unpack, math, or pack", cli.role);
        }
        config.role = parsed_role;
    }
    if (cli.checks) {
        config.checks = *cli.checks;
    }
    if (cli.warnings_as_errors) {
        config.warnings_as_errors = *cli.warnings_as_errors;
    }
    if (cli.min_confidence) {
        const std::optional<FindingConfidence> parsed{ParseFindingConfidence(*cli.min_confidence)};
        if (!parsed) {
            return MakeUsageError("unknown min-confidence '{0}', expected possible or definite", *cli.min_confidence);
        }
        config.min_confidence = *parsed;
    }
    if (cli.format) {
        const std::optional<OutputFormat> parsed{ParseOutputFormat(*cli.format)};
        if (!parsed) {
            return MakeUsageError("unknown format '{0}', expected text, json, or sarif", *cli.format);
        }
        config.format = *parsed;
    }
    if (cli.quiet) {
        config.quiet = *cli.quiet;
    }
    if (cli.show_clang_warnings) {
        config.show_clang_warnings = *cli.show_clang_warnings;
    }
    if (cli.jobs) {
        config.jobs = *cli.jobs;
    }

    if (cli.require_input && config.jit_log.empty() && config.compile_commands.empty()) {
        return MakeUsageError("no input specified: pass --jit-log, -p/--compile-commands, or set TTKL_INPUT_LOG");
    }
    if (llvm::Expected<GlobList> parsed_checks = GlobList::Parse(config.checks); !parsed_checks) {
        return MakeUsageError("invalid --checks value: {0}", llvm::toString(parsed_checks.takeError()));
    }
    if (llvm::Expected<GlobList> parsed_werror = GlobList::Parse(config.warnings_as_errors); !parsed_werror) {
        return MakeUsageError("invalid --warnings-as-errors value: {0}", llvm::toString(parsed_werror.takeError()));
    }

    return config;
}

void DumpConfig(const LintConfig& config, llvm::raw_ostream& out) {
    ConfigLayer layer;
    layer.checks = config.checks;
    layer.warnings_as_errors = config.warnings_as_errors;
    layer.min_confidence = config.min_confidence;
    layer.format = config.format;
    layer.quiet = config.quiet;
    layer.show_clang_warnings = config.show_clang_warnings;
    layer.jobs = config.jobs;

    llvm::yaml::Output output{out};
    output << layer;
}

}  // namespace tt::lint
