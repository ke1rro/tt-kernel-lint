#pragma once

#include <atomic>
#include <chrono>

namespace tt::lint::contract {

/** Measures the time since its construction. Fences keep the measured work between the two clock reads. */
class Stopwatch {
    using Clock = std::chrono::steady_clock;

    static Clock::time_point Now() {
        std::atomic_thread_fence(std::memory_order_seq_cst);
        const auto now{Clock::now()};
        std::atomic_thread_fence(std::memory_order_seq_cst);
        return now;
    }

    Clock::time_point start_{Now()};

public:
    [[nodiscard]] double Seconds() const { return std::chrono::duration<double>(Now() - start_).count(); }
};

}  // namespace tt::lint::contract
