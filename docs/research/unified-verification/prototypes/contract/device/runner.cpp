#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <tt-metalium/buffer.hpp>
#include <tt-metalium/circular_buffer_config.hpp>
#include <tt-metalium/distributed.hpp>
#include <tt-metalium/host_api.hpp>
#include <tt-metalium/tt_metal.hpp>

#include "impl/context/metal_context.hpp"
#include "impl/program/slow_dispatch.hpp"
#include "llrt/hal.hpp"

namespace {

namespace metal = tt::tt_metal;
using Clock = std::chrono::steady_clock;
using Words = std::vector<std::uint32_t>;

constexpr metal::CoreCoord kCore{0, 0};
constexpr std::uint32_t kTileBytes{2048};
constexpr std::uint32_t kInputTiles{8};
constexpr std::uint32_t kOutputTiles{16};
constexpr std::uint32_t kPoison{0xc2c8c2c8};
constexpr std::uint32_t kRegionBytes{1024};
constexpr std::uint32_t kGoDone{0};
constexpr std::size_t kThreads{3};
constexpr std::string_view kBufferOption{"--buffer="};

struct Schedule {
    std::uint32_t reader;
    std::array<std::uint32_t, kThreads> threads;
};

struct ExtraBuffer {
    std::uint32_t index;
    tt::DataFormat format;
};

struct Options {
    std::string kernel;
    std::string reader;
    std::string writer;
    std::uint32_t region_address;
    std::uint32_t input_tiles;
    std::vector<std::uint32_t> input_values;
    std::uint32_t output_tiles;
    double deadline_seconds;
    std::vector<std::uint32_t> arguments;
    std::vector<Schedule> schedules;
    std::vector<ExtraBuffer> extra_buffers;
};

[[nodiscard]] Clock::time_point FencedNow() {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const Clock::time_point now{Clock::now()};
    std::atomic_thread_fence(std::memory_order_seq_cst);
    return now;
}

[[nodiscard]] double SecondsSince(const Clock::time_point start) {
    return std::chrono::duration<double>(FencedNow() - start).count();
}

[[nodiscard]] Words ReadWords(metal::IDevice* const device, const std::uint32_t address, const std::uint32_t bytes) {
    Words words;
    metal::detail::ReadFromDeviceL1(device, kCore, address, bytes, words);
    return words;
}

std::uint32_t HashOf(const std::span<const std::uint32_t> words) {
    constexpr std::uint32_t kOffset{2166136261U};
    constexpr std::uint32_t kPrime{16777619U};
    std::uint32_t hash{kOffset};
    for (const auto word : words) {
        hash = (hash ^ word) * kPrime;
    }
    return hash;
}

void PrintWords(const char* const name, const std::span<const std::uint32_t> words) {
    std::printf("\"%s\":[", name);
    for (std::size_t i{0}; i < words.size(); ++i) {
        std::printf("%s%u", i == 0 ? "" : ",", words[i]);
    }
    std::printf("]");
}

void PrintProgress(const std::size_t launch, const Words& region) {
    std::printf("PROGRESS {\"launch\":%zu,", launch);
    PrintWords("region", region);
    std::printf("}\n");
    std::fflush(stdout);
}

[[nodiscard]] bool WaitUntilDone(
    metal::IDevice* const device,
    const std::size_t launch,
    const std::uint32_t region_address,
    const double deadline_seconds) {
    const auto address{static_cast<std::uint32_t>(metal::MetalContext::instance().hal().get_dev_addr(
        metal::HalProgrammableCoreType::TENSIX, metal::HalL1MemAddrType::GO_MSG))};
    Words region(kRegionBytes / sizeof(std::uint32_t), 0);
    const Clock::time_point start{FencedNow()};
    while (SecondsSince(start) < deadline_seconds) {
        if (Words current{ReadWords(device, region_address, kRegionBytes)}; current != region) {
            region = std::move(current);
            PrintProgress(launch, region);
        }
        if (ReadWords(device, address, sizeof(std::uint32_t)).front() >> 24 == kGoDone) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::vector<std::uint32_t> ParseNumbers(const std::string& text) {
    std::vector<std::uint32_t> numbers;
    std::istringstream stream{text};
    for (std::string item; std::getline(stream, item, ',');) {
        numbers.push_back(static_cast<std::uint32_t>(std::stoul(item, nullptr, 0)));
    }
    return numbers;
}

[[nodiscard]] Options Parse(const std::span<char* const> arguments) {
    const auto number{
        [&](const std::size_t i) { return static_cast<std::uint32_t>(std::stoul(arguments[i], nullptr, 0)); }};
    Options options{
        .kernel = arguments[1],
        .reader = arguments[2],
        .writer = arguments[3],
        .region_address = number(4),
        .input_tiles = number(5),
        .input_values = ParseNumbers(arguments[6]),
        .output_tiles = number(7),
        .deadline_seconds = std::stod(arguments[8]),
        .arguments = ParseNumbers(arguments[9]),
        .schedules = {},
        .extra_buffers = {}};
    for (const std::string text : arguments.subspan(10)) {
        if (text.starts_with(kBufferOption)) {
            const auto buffer{ParseNumbers(text.substr(kBufferOption.size()))};
            options.extra_buffers.push_back({buffer.at(0), static_cast<tt::DataFormat>(buffer.at(1))});
            continue;
        }
        const auto delays{ParseNumbers(text)};
        options.schedules.push_back({delays.at(0), {delays.at(1), delays.at(2), delays.at(3)}});
    }
    return options;
}

void AddBuffer(
    metal::Program& program,
    const std::uint32_t index,
    const tt::DataFormat format,
    const std::uint32_t tiles,
    metal::Buffer* const storage) {
    const auto tile_bytes{static_cast<std::uint32_t>(tt::tile_size(format))};
    auto config{metal::CircularBufferConfig(tiles * tile_bytes, {{index, format}}).set_page_size(index, tile_bytes)};
    if (storage != nullptr) {
        config.set_globally_allocated_address(*storage);
    }
    metal::CreateCircularBuffer(program, kCore, config);
}

[[nodiscard]] metal::Program Build(
    const Options& options,
    const Schedule& schedule,
    metal::Buffer& left,
    metal::Buffer& right,
    metal::Buffer& output,
    metal::Buffer& received) {
    metal::Program program{metal::CreateProgram()};
    AddBuffer(program, 0, tt::DataFormat::Float16_b, kInputTiles, &left);
    AddBuffer(program, 1, tt::DataFormat::Float16_b, kInputTiles, &right);
    AddBuffer(program, 16, tt::DataFormat::Float16_b, kOutputTiles, &output);
    for (const auto& [index, format] : options.extra_buffers) {
        AddBuffer(program, index, format, kInputTiles, nullptr);
    }
    const auto reader{metal::CreateKernel(
        program,
        options.reader,
        kCore,
        metal::DataMovementConfig{
            .processor = metal::DataMovementProcessor::RISCV_1, .noc = metal::NOC::RISCV_1_default})};
    const auto writer{metal::CreateKernel(
        program,
        options.writer,
        kCore,
        metal::DataMovementConfig{
            .processor = metal::DataMovementProcessor::RISCV_0, .noc = metal::NOC::RISCV_0_default})};
    const auto compute{metal::CreateKernel(program, options.kernel, kCore, metal::ComputeConfig{})};
    metal::SetRuntimeArgs(
        program,
        reader,
        kCore,
        {options.input_tiles, schedule.reader, options.input_values.at(0), options.input_values.at(1)});
    metal::SetRuntimeArgs(
        program, writer, kCore, {options.output_tiles, kOutputTiles, static_cast<std::uint32_t>(received.address())});
    std::vector<std::uint32_t> arguments{options.arguments};
    arguments.insert(arguments.end(), schedule.threads.begin(), schedule.threads.end());
    metal::SetRuntimeArgs(program, compute, kCore, arguments);
    return program;
}

}  // namespace

int main(const int argc, char* const* const argv) {
    if (argc < 11) {
        std::fprintf(
            stderr,
            "usage: runner COMPUTE READER WRITER REGION_ADDRESS INPUT_TILES INPUT_VALUES OUTPUT_TILES DEADLINE "
            "COMPUTE_ARGUMENTS "
            "SCHEDULE... [--buffer=INDEX,FORMAT]...\n"
            "INPUT_VALUES and COMPUTE_ARGUMENTS are lists separated by commas. SCHEDULE is READER,UNPACK,MATH,PACK in "
            "cycles. The three "
            "compute delays follow the compute arguments. A launch that does not finish ends the run. --buffer adds a "
            "circular "
            "buffer with the number of a tt::DataFormat.\n");
        return 2;
    }
    const Options options{Parse({argv, static_cast<std::size_t>(argc)})};
    const auto mesh{metal::distributed::MeshDevice::create_unit_mesh(0)};
    metal::IDevice* const device{mesh->get_devices().front()};
    const auto allocate{[&](const std::uint32_t bytes) {
        return metal::distributed::MeshBuffer::create(
            metal::distributed::ReplicatedBufferConfig{.size = bytes},
            metal::distributed::DeviceLocalBufferConfig{.page_size = bytes, .buffer_type = metal::BufferType::L1},
            mesh.get());
    }};
    const auto left{allocate(kInputTiles * kTileBytes)};
    const auto right{allocate(kInputTiles * kTileBytes)};
    const auto output{allocate(kOutputTiles * kTileBytes)};
    const auto received{allocate(32)};
    bool is_done{true};
    for (std::size_t launch{0}; launch < options.schedules.size() && is_done; ++launch) {
        for (const auto& [buffer, tiles] :
             {std::pair{left->get_reference_buffer(), kInputTiles},
              {right->get_reference_buffer(), kInputTiles},
              {output->get_reference_buffer(), kOutputTiles}}) {
            Words poison(tiles * kTileBytes / sizeof(std::uint32_t), kPoison);
            metal::detail::WriteToDeviceL1(device, kCore, static_cast<std::uint32_t>(buffer->address()), poison);
        }
        Words empty(8, 0);
        metal::detail::WriteToDeviceL1(device, kCore, static_cast<std::uint32_t>(received->address()), empty);
        Words region(kRegionBytes / sizeof(std::uint32_t), 0);
        metal::detail::WriteToDeviceL1(device, kCore, options.region_address, region);

        metal::Program program{Build(
            options,
            options.schedules[launch],
            *left->get_reference_buffer(),
            *right->get_reference_buffer(),
            *output->get_reference_buffer(),
            *received->get_reference_buffer())};
        metal::slow_dispatch::LaunchProgramAsync(*device, program, false);
        const Clock::time_point start{FencedNow()};
        is_done = WaitUntilDone(device, launch, options.region_address, options.deadline_seconds);
        const double seconds{SecondsSince(start)};

        const Words tiles{ReadWords(device, static_cast<std::uint32_t>(output->address()), kOutputTiles * kTileBytes)};
        Words samples;
        for (std::uint32_t tile{0}; tile < kOutputTiles; ++tile) {
            const std::span<const std::uint32_t> words{std::span{tiles}.subspan(
                tile * kTileBytes / sizeof(std::uint32_t), kTileBytes / sizeof(std::uint32_t))};
            const bool is_uniform{std::ranges::all_of(words, [&](const auto word) { return word == words.front(); })};
            samples.push_back(words.front());
            samples.push_back(is_uniform ? 0 : HashOf(words));
        }
        std::printf(
            "RESULT {\"launch\":%zu,\"done\":%s,\"seconds\":%.6f,", launch, is_done ? "true" : "false", seconds);
        const Words count{ReadWords(device, static_cast<std::uint32_t>(received->address()), sizeof(std::uint32_t))};
        PrintWords("received", count);
        std::printf(",");
        PrintWords("tiles", samples);
        std::printf(",");
        PrintWords("region", ReadWords(device, options.region_address, kRegionBytes));
        std::printf("}\n");
        std::fflush(stdout);
    }
    std::quick_exit(0);
}
