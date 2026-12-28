#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace {

constexpr const char* kEventsEnvVar{"TTKL_CAPTURE_EVENTS"};
constexpr const char* kOriginalPathEnvVar{"TTKL_ORIGINAL_PATH"};

[[nodiscard]] std::string GetCurrentDirectory() {
    std::string buffer(256, '\0');
    while (true) {
        if (::getcwd(buffer.data(), buffer.size()) != nullptr) {
            buffer.resize(std::strlen(buffer.c_str()));
            return buffer;
        }
        if (errno != ERANGE) {
            return {};
        }
        buffer.resize(buffer.size() * 2);
    }
}

[[nodiscard]] std::string_view Basename(std::string_view path) noexcept {
    const std::size_t slash{path.rfind('/')};
    return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

[[nodiscard]] bool IsKeyValueSetting(std::string_view token) noexcept {
    return !token.empty() && token.front() != '-' && token.find('=') != std::string_view::npos;
}

[[nodiscard]] bool IsKernelCompilerInvocation(
    std::string_view compiler, const std::vector<std::string_view>& args) noexcept {
    if (Basename(compiler).find("riscv") != std::string_view::npos) {
        return true;
    }
    for (const std::string_view arg : args) {
        if (arg == "-DKERNEL_BUILD" || arg.starts_with("-DCOMPILE_FOR_TRISC") ||
            arg.starts_with("-DCOMPILE_FOR_BRISC") || arg.starts_with("-DCOMPILE_FOR_NCRISC")) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool IsCompileAction(const std::vector<std::string_view>& args) noexcept {
    bool has_compile_flag{false};
    for (std::size_t index{0}; index < args.size(); ++index) {
        if (args[index] == "-x" && index + 1 < args.size() && args[index + 1] == "c++-header") {
            return false;
        }
        if (args[index] == "-c") {
            has_compile_flag = true;
        }
    }
    return has_compile_flag;
}

[[nodiscard]] bool OptionTakesSeparateValue(std::string_view option) noexcept {
    return option == "-o" || option == "-MF" || option == "-MT" || option == "-MQ" || option == "-include" ||
           option == "-imacros" || option == "-isystem" || option == "-iquote" || option == "-idirafter" ||
           option == "-isysroot" || option == "-I" || option == "-x" || option == "--param" || option == "-D" ||
           option == "-U";
}

[[nodiscard]] std::string_view ExtractSourceFile(const std::vector<std::string_view>& args) noexcept {
    for (std::size_t index{args.size()}; index-- > 1;) {
        if (args[index] == "-o" && args[index - 1] == "-c" && index + 2 < args.size()) {
            return args[index + 2];
        }
    }
    for (std::size_t index{0}; index < args.size(); ++index) {
        const std::string_view arg{args[index]};
        if (OptionTakesSeparateValue(arg)) {
            ++index;
            continue;
        }
        if (!arg.empty() && arg.front() != '-') {
            return arg;
        }
    }
    return {};
}

void AppendJsonEscaped(std::string& out, std::string_view text) {
    static constexpr std::string_view kHex{"0123456789abcdef"};
    out.push_back('"');
    for (const char ch : text) {
        const auto byte{static_cast<unsigned char>(ch)};
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (byte < 0x20U) {
                    out += "\\u00";
                    out.push_back(kHex[(byte >> 4U) & 0x0FU]);
                    out.push_back(kHex[byte & 0x0FU]);
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    out.push_back('"');
}

[[nodiscard]] std::string FormatEventJsonLine(
    std::string_view directory, std::string_view file, const std::vector<std::string_view>& argv) {
    std::string line;
    line.reserve(256);
    line += "{\"directory\":";
    AppendJsonEscaped(line, directory);
    line += ",\"file\":";
    AppendJsonEscaped(line, file);
    line += ",\"arguments\":[";
    for (std::size_t index{0}; index < argv.size(); ++index) {
        if (index > 0) {
            line.push_back(',');
        }
        AppendJsonEscaped(line, argv[index]);
    }
    line += "]}\n";
    return line;
}

void AppendLockedLine(const char* events_path, std::string_view line) {
    const int fd{::open(events_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644)};
    if (fd < 0) {
        return;
    }
    while (::flock(fd, LOCK_EX) < 0 && errno == EINTR) {
    }
    std::size_t written{0};
    while (written < line.size()) {
        const ssize_t chunk{::write(fd, line.data() + written, line.size() - written)};
        if (chunk < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        written += static_cast<std::size_t>(chunk);
    }
    while (::flock(fd, LOCK_UN) < 0 && errno == EINTR) {
    }
    ::close(fd);
}

[[noreturn]] void ExecDirect(int argc, char** argv, int start_index) {
    std::vector<char*> exec_argv;
    exec_argv.reserve(static_cast<std::size_t>(argc) - static_cast<std::size_t>(start_index) + 1U);
    for (int index{start_index}; index < argc; ++index) {
        exec_argv.push_back(argv[index]);
    }
    exec_argv.push_back(nullptr);
    ::execvp(exec_argv[0], exec_argv.data());
    const int saved_errno{errno};
    std::fprintf(stderr, "ttkl-capture-shim: failed to exec '%s': %s\n", exec_argv[0], std::strerror(saved_errno));
    std::_Exit(127);
}

[[noreturn]] void DelegateToRealCcache(int argc, char** argv, int fallback_compiler_index) {
    if (const char* original_path = std::getenv(kOriginalPathEnvVar);
        original_path != nullptr && *original_path != '\0') {
        ::setenv("PATH", original_path, 1);
        std::vector<char*> ccache_argv;
        ccache_argv.reserve(static_cast<std::size_t>(argc) + 1U);
        std::string ccache_name{"ccache"};
        ccache_argv.push_back(ccache_name.data());
        for (int index{1}; index < argc; ++index) {
            ccache_argv.push_back(argv[index]);
        }
        ccache_argv.push_back(nullptr);
        ::execvp("ccache", ccache_argv.data());
    }
    if (fallback_compiler_index < argc && argv[fallback_compiler_index][0] != '-') {
        ExecDirect(argc, argv, fallback_compiler_index);
    }
    std::fprintf(stderr, "ttkl-capture-shim: real 'ccache' not found on original PATH\n");
    std::_Exit(127);
}

}  // namespace

int main(int argc, char** argv) {
    int compiler_index{1};
    while (compiler_index < argc && IsKeyValueSetting(argv[compiler_index])) {
        ++compiler_index;
    }

    if (compiler_index >= argc || argv[compiler_index][0] == '-') {
        DelegateToRealCcache(argc, argv, compiler_index);
    }

    std::vector<std::string_view> compiler_args;
    compiler_args.reserve(static_cast<std::size_t>(argc - compiler_index - 1));
    for (int index{compiler_index + 1}; index < argc; ++index) {
        compiler_args.emplace_back(argv[index]);
    }

    if (!IsKernelCompilerInvocation(argv[compiler_index], compiler_args)) {
        DelegateToRealCcache(argc, argv, compiler_index);
    }

    if (const char* events_path = std::getenv(kEventsEnvVar);
        events_path != nullptr && *events_path != '\0' && IsCompileAction(compiler_args)) {
        std::vector<std::string_view> full_argv;
        full_argv.reserve(static_cast<std::size_t>(argc - compiler_index));
        for (int index{compiler_index}; index < argc; ++index) {
            full_argv.emplace_back(argv[index]);
        }
        const std::string directory{GetCurrentDirectory()};
        const std::string_view source{ExtractSourceFile(compiler_args)};
        const std::string record{FormatEventJsonLine(directory, source, full_argv)};
        AppendLockedLine(events_path, record);
    }

    ExecDirect(argc, argv, compiler_index);
}
