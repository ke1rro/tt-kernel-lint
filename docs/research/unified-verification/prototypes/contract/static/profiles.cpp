#include "profiles.hpp"

#include <algorithm>
#include <array>
#include <string_view>

namespace ttc {
namespace {

constexpr auto kBlackholeIncludes{std::to_array<std::string_view>({
    "compiler/riscv-tt-elf/include/c++/15.1.0",
    "compiler/riscv-tt-elf/include/c++/15.1.0/riscv-tt-elf/bh-ilp32",
    "compiler/riscv-tt-elf/include/c++/15.1.0/backward",
    "compiler/lib/gcc/riscv-tt-elf/15.1.0/include",
    "compiler/lib/gcc/riscv-tt-elf/15.1.0/include-fixed",
    "compiler/riscv-tt-elf/include",
})};

constexpr auto kBlackholeCpus{std::to_array<tt::lint::CpuMapping>({
    {"tt-bh-tensix", "riscv32-unknown-elf", "rv32im_zicsr_zifencei_zaamo_zba_zbb_zbkb", "ilp32", kBlackholeIncludes},
})};

}  // namespace

const tt::lint::ToolchainProfile& ProfileFor(const tt::lint::CompileCommand& command) {
    static const tt::lint::ToolchainProfile kBlackhole{[] {
        auto profile{tt::lint::WormholeSfpiProfile()};
        profile.name = "blackhole-sfpi-7.90.0";
        profile.cpus = kBlackholeCpus;
        return profile;
    }()};
    const bool is_blackhole{std::ranges::find(command.arguments, "-mcpu=tt-bh-tensix") != command.arguments.end()};
    return is_blackhole ? kBlackhole : tt::lint::WormholeSfpiProfile();
}

}  // namespace ttc
