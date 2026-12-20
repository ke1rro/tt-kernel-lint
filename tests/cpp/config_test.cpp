#include "ttkl/cli/config.hpp"

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/raw_ostream.h"

#include "ttkl/check/check.hpp"
#include "ttkl/compilation_ctx.hpp"

namespace tt::lint {
namespace {

[[nodiscard]] std::optional<std::string> EmptyEnv(llvm::StringRef /*name*/) { return std::nullopt; }

void AddVirtualFile(llvm::vfs::InMemoryFileSystem& fs, llvm::StringRef path, llvm::StringRef contents) {
    ASSERT_TRUE(fs.addFile(path, /*ModificationTime=*/0, llvm::MemoryBuffer::getMemBufferCopy(contents, path)));
}

[[nodiscard]] std::string ExpectUsageError(llvm::Error error) {
    std::string message;
    bool saw_usage_error{false};
    llvm::handleAllErrors(std::move(error), [&](const UsageError& usage_error) {
        saw_usage_error = true;
        message = usage_error.message();
    });
    EXPECT_TRUE(saw_usage_error);
    return message;
}

TEST(ConfigTest, ParsesAndFormatsOutputFormat) {
    EXPECT_EQ(OutputFormatName(OutputFormat::kText), "text");
    EXPECT_EQ(OutputFormatName(OutputFormat::kJson), "json");
    EXPECT_EQ(OutputFormatName(OutputFormat::kSarif), "sarif");
    EXPECT_EQ(ParseOutputFormat("text"), OutputFormat::kText);
    EXPECT_EQ(ParseOutputFormat("json"), OutputFormat::kJson);
    EXPECT_EQ(ParseOutputFormat("sarif"), OutputFormat::kSarif);
    EXPECT_EQ(ParseOutputFormat("xml"), std::nullopt);
    EXPECT_EQ(ParseOutputFormat("JSON"), std::nullopt);
}

TEST(ConfigTest, ParsesValidPartialAndEmptyYaml) {
    const ConfigLayer full{llvm::cantFail(ParseConfigYaml(
        R"(
Checks: '-*,tt-exu-*,tt-dst-*'
WarningsAsErrors: 'tt-exu-*'
MinConfidence: definite
Format: sarif
Quiet: true
ShowClangWarnings: true
Jobs: 4
)",
        ".tt-kernel-lint.yaml"))};
    EXPECT_EQ(full.checks, "-*,tt-exu-*,tt-dst-*");
    EXPECT_EQ(full.warnings_as_errors, "tt-exu-*");
    EXPECT_EQ(full.min_confidence, FindingConfidence::kDefinite);
    EXPECT_EQ(full.format, OutputFormat::kSarif);
    EXPECT_EQ(full.quiet, true);
    EXPECT_EQ(full.show_clang_warnings, true);
    EXPECT_EQ(full.jobs, 4U);

    const ConfigLayer partial{llvm::cantFail(ParseConfigYaml("Format: json\n", "partial.yaml"))};
    EXPECT_FALSE(partial.checks.has_value());
    EXPECT_FALSE(partial.warnings_as_errors.has_value());
    EXPECT_FALSE(partial.min_confidence.has_value());
    EXPECT_EQ(partial.format, OutputFormat::kJson);
    EXPECT_FALSE(partial.quiet.has_value());
    EXPECT_FALSE(partial.show_clang_warnings.has_value());
    EXPECT_FALSE(partial.jobs.has_value());

    const ConfigLayer empty{llvm::cantFail(ParseConfigYaml("# comment only\n---\n\n", "empty.yaml"))};
    EXPECT_FALSE(empty.checks.has_value());
    EXPECT_FALSE(empty.format.has_value());
}

TEST(ConfigTest, RejectsInvalidYamlAsUsageError) {
    llvm::Expected<ConfigLayer> unknown_key{ParseConfigYaml("UnknownKey: 123\n", "bad.yaml")};
    ASSERT_FALSE(static_cast<bool>(unknown_key));
    EXPECT_NE(ExpectUsageError(unknown_key.takeError()).find("bad.yaml"), std::string::npos);

    llvm::Expected<ConfigLayer> bad_enum{ParseConfigYaml("Format: html\n", "bad_enum.yaml")};
    ASSERT_FALSE(static_cast<bool>(bad_enum));
    EXPECT_NE(ExpectUsageError(bad_enum.takeError()).find("bad_enum.yaml"), std::string::npos);

    llvm::Expected<ConfigLayer> bad_confidence{ParseConfigYaml("MinConfidence: high\n", "bad_conf.yaml")};
    ASSERT_FALSE(static_cast<bool>(bad_confidence));
    EXPECT_FALSE(ExpectUsageError(bad_confidence.takeError()).empty());

    llvm::Expected<ConfigLayer> broken_syntax{ParseConfigYaml("Checks: [unclosed\n", "broken.yaml")};
    ASSERT_FALSE(static_cast<bool>(broken_syntax));
    EXPECT_FALSE(ExpectUsageError(broken_syntax.takeError()).empty());
}

TEST(ConfigTest, FindsConfigFileWalkingUpward) {
    llvm::vfs::InMemoryFileSystem fs;
    AddVirtualFile(fs, "/repo/.tt-kernel-lint.yaml", "Quiet: true\n");
    AddVirtualFile(fs, "/repo/sub/deep/file.cpp", "");

    EXPECT_EQ(FindConfigFile("/repo/sub/deep", fs), "/repo/.tt-kernel-lint.yaml");
    EXPECT_EQ(FindConfigFile("/repo", fs), "/repo/.tt-kernel-lint.yaml");
    EXPECT_EQ(FindConfigFile("/elsewhere", fs), std::nullopt);

    AddVirtualFile(fs, "/repo/sub/.tt-kernel-lint.yaml", "Quiet: false\n");
    EXPECT_EQ(FindConfigFile("/repo/sub/deep", fs), "/repo/sub/.tt-kernel-lint.yaml");

    AddVirtualFile(fs, "/repo/sub/deep/.tt-kernel-lint.yaml/nested.txt", "");
    EXPECT_EQ(FindConfigFile("/repo/sub/deep", fs), "/repo/sub/.tt-kernel-lint.yaml");
}

TEST(ConfigTest, AppliesStrictPrecedenceAcrossDefaultsYamlEnvAndCli) {
    llvm::vfs::InMemoryFileSystem fs;
    AddVirtualFile(
        fs,
        "/repo/.tt-kernel-lint.yaml",
        R"(
Checks: 'tt-exu-*'
WarningsAsErrors: 'tt-exu-state'
MinConfidence: definite
Format: json
Quiet: true
ShowClangWarnings: true
Jobs: 2
)");

    const auto env_with_log = [](llvm::StringRef name) -> std::optional<std::string> {
        if (name == kInputLogEnvVar) {
            return std::string{"/env/jit.log"};
        }
        return std::nullopt;
    };

    CliOptions cli;
    const LintConfig from_yaml_and_env{llvm::cantFail(ResolveConfig(cli, env_with_log, fs, "/repo/kernels/compute"))};
    EXPECT_EQ(from_yaml_and_env.jit_log, "/env/jit.log");
    EXPECT_TRUE(from_yaml_and_env.compile_commands.empty());
    EXPECT_EQ(from_yaml_and_env.checks, "tt-exu-*");
    EXPECT_EQ(from_yaml_and_env.warnings_as_errors, "tt-exu-state");
    EXPECT_EQ(from_yaml_and_env.min_confidence, FindingConfidence::kDefinite);
    EXPECT_EQ(from_yaml_and_env.format, OutputFormat::kJson);
    EXPECT_TRUE(from_yaml_and_env.quiet);
    EXPECT_TRUE(from_yaml_and_env.show_clang_warnings);
    EXPECT_EQ(from_yaml_and_env.jobs, 2U);
    EXPECT_EQ(from_yaml_and_env.config_file, "/repo/.tt-kernel-lint.yaml");

    cli.compile_commands = "/build/dir";
    cli.checks = "*";
    cli.warnings_as_errors = "";
    cli.min_confidence = "possible";
    cli.format = "sarif";
    cli.quiet = false;
    cli.show_clang_warnings = false;
    cli.jobs = 0U;
    cli.role = "math";
    cli.kernel = "add_compute/0";
    cli.source_files = {"kernels/add.cpp"};
    cli.print_translation = true;

    const LintConfig from_cli{llvm::cantFail(ResolveConfig(cli, env_with_log, fs, "/repo/kernels/compute"))};
    EXPECT_TRUE(from_cli.jit_log.empty());
    EXPECT_EQ(from_cli.compile_commands, "/build/dir");
    EXPECT_EQ(from_cli.checks, "*");
    EXPECT_EQ(from_cli.warnings_as_errors, "");
    EXPECT_EQ(from_cli.min_confidence, FindingConfidence::kPossible);
    EXPECT_EQ(from_cli.format, OutputFormat::kSarif);
    EXPECT_FALSE(from_cli.quiet);
    EXPECT_FALSE(from_cli.show_clang_warnings);
    EXPECT_EQ(from_cli.jobs, 0U);
    EXPECT_EQ(from_cli.role, ThreadRole::kMath);
    EXPECT_EQ(from_cli.kernel, "add_compute/0");
    EXPECT_EQ(from_cli.source_files, (std::vector<std::string>{"kernels/add.cpp"}));
    EXPECT_TRUE(from_cli.print_translation);
}

TEST(ConfigTest, HonorsNoConfigAndExplicitConfigFileAndQueryMode) {
    llvm::vfs::InMemoryFileSystem fs;
    AddVirtualFile(fs, "/repo/.tt-kernel-lint.yaml", "Quiet: true\nFormat: json\n");
    AddVirtualFile(fs, "/custom/my.yaml", "Format: sarif\n");

    CliOptions no_cfg;
    no_cfg.jit_log = "/tmp/jit.log";
    no_cfg.no_config = true;
    const LintConfig defaults{llvm::cantFail(ResolveConfig(no_cfg, EmptyEnv, fs, "/repo"))};
    EXPECT_FALSE(defaults.quiet);
    EXPECT_EQ(defaults.format, OutputFormat::kText);
    EXPECT_FALSE(defaults.config_file.has_value());

    CliOptions explicit_cfg;
    explicit_cfg.config_file = "/custom/my.yaml";
    explicit_cfg.require_input = false;
    const LintConfig loaded{llvm::cantFail(ResolveConfig(explicit_cfg, EmptyEnv, fs, "/repo"))};
    EXPECT_EQ(loaded.format, OutputFormat::kSarif);
    EXPECT_EQ(loaded.config_file, "/custom/my.yaml");
    EXPECT_TRUE(loaded.jit_log.empty());
}

TEST(ConfigTest, ValidatesInvalidOptionsAndReturnsUsageError) {
    llvm::vfs::InMemoryFileSystem fs;
    AddVirtualFile(fs, "/badglob/.tt-kernel-lint.yaml", "Checks: 'INVALID_GLOB'\n");

    {
        CliOptions cli;
        cli.jit_log = "a.log";
        cli.compile_commands = "build/";
        llvm::Expected<LintConfig> result{ResolveConfig(cli, EmptyEnv, fs, "/empty")};
        ASSERT_FALSE(static_cast<bool>(result));
        EXPECT_NE(ExpectUsageError(result.takeError()).find("--jit-log"), std::string::npos);
    }
    {
        CliOptions cli;
        llvm::Expected<LintConfig> result{ResolveConfig(cli, EmptyEnv, fs, "/empty")};
        ASSERT_FALSE(static_cast<bool>(result));
        EXPECT_NE(ExpectUsageError(result.takeError()).find("TTKL_INPUT_LOG"), std::string::npos);
    }
    {
        CliOptions cli;
        cli.jit_log = "a.log";
        cli.config_file = "/custom.yaml";
        cli.no_config = true;
        llvm::Expected<LintConfig> result{ResolveConfig(cli, EmptyEnv, fs, "/empty")};
        ASSERT_FALSE(static_cast<bool>(result));
        EXPECT_NE(ExpectUsageError(result.takeError()).find("--no-config"), std::string::npos);
    }
    {
        CliOptions cli;
        cli.jit_log = "a.log";
        cli.config_file = "/does/not/exist.yaml";
        llvm::Expected<LintConfig> result{ResolveConfig(cli, EmptyEnv, fs, "/empty")};
        ASSERT_FALSE(static_cast<bool>(result));
        EXPECT_NE(ExpectUsageError(result.takeError()).find("does/not/exist.yaml"), std::string::npos);
    }
    {
        CliOptions cli;
        cli.jit_log = "a.log";
        cli.role = "brisc";
        llvm::Expected<LintConfig> result{ResolveConfig(cli, EmptyEnv, fs, "/empty")};
        ASSERT_FALSE(static_cast<bool>(result));
        EXPECT_NE(ExpectUsageError(result.takeError()).find("brisc"), std::string::npos);
    }
    {
        CliOptions cli;
        cli.jit_log = "a.log";
        cli.min_confidence = "maybe";
        llvm::Expected<LintConfig> result{ResolveConfig(cli, EmptyEnv, fs, "/empty")};
        ASSERT_FALSE(static_cast<bool>(result));
        EXPECT_NE(ExpectUsageError(result.takeError()).find("maybe"), std::string::npos);
    }
    {
        CliOptions cli;
        cli.jit_log = "a.log";
        cli.format = "csv";
        llvm::Expected<LintConfig> result{ResolveConfig(cli, EmptyEnv, fs, "/empty")};
        ASSERT_FALSE(static_cast<bool>(result));
        EXPECT_NE(ExpectUsageError(result.takeError()).find("csv"), std::string::npos);
    }
    {
        CliOptions cli;
        cli.jit_log = "a.log";
        llvm::Expected<LintConfig> result{ResolveConfig(cli, EmptyEnv, fs, "/badglob")};
        ASSERT_FALSE(static_cast<bool>(result));
        EXPECT_NE(ExpectUsageError(result.takeError()).find("--checks"), std::string::npos);
    }
    {
        CliOptions cli;
        cli.jit_log = "a.log";
        cli.warnings_as_errors = "-";
        llvm::Expected<LintConfig> result{ResolveConfig(cli, EmptyEnv, fs, "/empty")};
        ASSERT_FALSE(static_cast<bool>(result));
        EXPECT_NE(ExpectUsageError(result.takeError()).find("--warnings-as-errors"), std::string::npos);
    }
}

TEST(ConfigTest, DumpConfigRoundTripsThroughParseConfigYaml) {
    LintConfig config;
    config.checks = "-*,tt-exu-*,tt-kernel-exit";
    config.warnings_as_errors = "tt-exu-*";
    config.min_confidence = FindingConfidence::kDefinite;
    config.format = OutputFormat::kSarif;
    config.quiet = true;
    config.show_clang_warnings = true;
    config.jobs = 6U;

    std::string dumped;
    llvm::raw_string_ostream stream{dumped};
    DumpConfig(config, stream);

    const ConfigLayer reparsed{llvm::cantFail(ParseConfigYaml(dumped, "dumped.yaml"))};
    EXPECT_EQ(reparsed.checks, config.checks);
    EXPECT_EQ(reparsed.warnings_as_errors, config.warnings_as_errors);
    EXPECT_EQ(reparsed.min_confidence, config.min_confidence);
    EXPECT_EQ(reparsed.format, config.format);
    EXPECT_EQ(reparsed.quiet, config.quiet);
    EXPECT_EQ(reparsed.show_clang_warnings, config.show_clang_warnings);
    EXPECT_EQ(reparsed.jobs, config.jobs);
}

}  // namespace
}  // namespace tt::lint
