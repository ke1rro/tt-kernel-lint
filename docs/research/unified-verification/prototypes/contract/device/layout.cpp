#include <cstdio>

#define COMPILE_FOR_TRISC 0
#include "ttc/monitor.hpp"

int main() {
    std::printf("%zu\n", offsetof(ttc::monitor::Region, logs) / sizeof(std::uint32_t));
    return 0;
}
