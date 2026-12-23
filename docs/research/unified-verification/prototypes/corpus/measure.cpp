// Runs a command once and prints its wall time, CPU time, peak resident memory and exit status as JSON.
//
// usage: measure OUTPUT_FILE COMMAND [ARGUMENT]...      stdout and stderr of the command go to OUTPUT_FILE
//
// The measured region starts before fork and ends after wait4 returns. Each clock read stands between two sequentially
// consistent thread fences.
#include <sys/resource.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace {

using Clock = std::chrono::steady_clock;

[[nodiscard]] Clock::time_point FencedNow() {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const Clock::time_point now{Clock::now()};
    std::atomic_thread_fence(std::memory_order_seq_cst);
    return now;
}

[[nodiscard]] constexpr double Seconds(const timeval& value) {
    return static_cast<double>(value.tv_sec) + static_cast<double>(value.tv_usec) * 1e-6;
}

[[noreturn]] void Execute(const char* const output, char* const* const command) {
    const int file{open(output, O_WRONLY | O_CREAT | O_TRUNC, 0644)};
    if (file >= 0 && dup2(file, STDOUT_FILENO) >= 0 && dup2(file, STDERR_FILENO) >= 0) {
        execvp(command[0], command);
    }
    std::perror("measure");
    _exit(127);
}

}  // namespace

int main(const int argc, char* const* const argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: measure OUTPUT_FILE COMMAND [ARGUMENT]...\n");
        return 2;
    }
    const Clock::time_point start{FencedNow()};
    const pid_t child{fork()};
    if (child == 0) {
        Execute(argv[1], argv + 2);
    }
    int status{0};
    rusage usage{};
    if (child < 0 || wait4(child, &status, 0, &usage) != child) {
        std::perror("measure");
        return 2;
    }
    const Clock::time_point end{FencedNow()};
    const double wall{std::chrono::duration<double>(end - start).count()};
    const int exit_code{WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status)};
    std::printf(
        "{\"seconds\":%.6f,\"cpu_seconds\":%.6f,\"max_rss_kib\":%ld,\"exit\":%d}\n",
        wall,
        Seconds(usage.ru_utime) + Seconds(usage.ru_stime),
        usage.ru_maxrss,
        exit_code);
    return 0;
}
