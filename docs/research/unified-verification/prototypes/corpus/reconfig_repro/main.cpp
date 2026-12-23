// Standalone reproduction of the pack reconfiguration defect. Device code, circular buffers and stimuli follow
// tests/tt_metal/tt_metal/llk/test_reconfig.cpp (TensixTileCopyReconfigExplicitSplitDstAcc) at TT-Metal 07fac6de536.
// It differs in three ways: the number of blocks and the compute kernel are arguments, and the raw outputs are
// reported.
//
// usage: reconfig_repro KERNEL_DIR KERNEL_FILE BLOCKS [CONFIG_INDEX|all] [distinct]
// Configurations follow the nested loops of the upstream test, each flag running over true, then false. The inputs are
// the upstream constants 1, 127 and 1/128; "distinct" gives each block its own srcA value. The tolerance is the
// upstream one. Prints one JSON object per configuration. REPRO_DUMP=PREFIX also writes the raw CB16 output to
// PREFIX.<config>.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <tt-metalium/bfloat8.hpp>
#include <tt-metalium/constants.hpp>
#include <tt-metalium/distributed.hpp>
#include <tt-metalium/host_api.hpp>
#include <tt-metalium/tt_metal.hpp>

namespace {

using namespace tt;
using namespace tt::tt_metal;

using Device = std::shared_ptr<distributed::MeshDevice>;
using Buffer = std::shared_ptr<distributed::MeshBuffer>;
using Words = std::vector<std::uint32_t>;

constexpr CoreCoord kCore{0, 0};
constexpr std::uint32_t kElements{constants::TILE_HW};
constexpr std::uint32_t kFloat32TileBytes{4 * kElements};
constexpr std::uint32_t kFloat16TileBytes{2 * kElements};
constexpr std::uint32_t kUnwrittenWord{0xDEADBEEF};
constexpr float kTolerance{0.0155f};
constexpr int kConfigCount{32};

struct Config {
    bool explicit_reconfig;
    bool split;
    bool fp32_dest_acc;
    bool block_copy;
    bool dst_full_sync;
};

constexpr Config MakeConfig(const int index) {
    return Config{(index & 16) == 0, (index & 8) == 0, (index & 4) == 0, (index & 2) == 0, (index & 1) == 0};
}

struct Options {
    std::string kernel_dir;
    std::string kernel_file;
    std::uint32_t blocks;
    bool distinct;
};

struct Buffers {
    Buffer in0, in1, in2, out0, out1;
};

struct Stimuli {
    std::vector<float> in0, in1, in2, expected;
};

struct Comparison {
    std::size_t mismatched{0};
    std::size_t first_mismatch{0};
    std::vector<std::size_t> mismatched_per_block;
    std::vector<float> first_value_per_block;
    std::vector<float> first_expected_per_block;
};

[[nodiscard]] bool IsClose(const float actual, const float expected) {
    return std::isfinite(actual) &&
           std::fabs(actual - expected) <= kTolerance * std::max(std::fabs(actual), std::fabs(expected));
}

[[nodiscard]] Comparison Compare(
    const std::span<const float> actual, const std::span<const float> expected, const std::uint32_t blocks) {
    Comparison result{};
    result.mismatched_per_block.assign(blocks, 0);
    for (std::uint32_t block{0}; block < blocks; ++block) {
        const std::size_t first{static_cast<std::size_t>(block) * kElements};
        result.first_value_per_block.push_back(actual[first]);
        result.first_expected_per_block.push_back(expected[first]);
        for (std::size_t index{first}; index < first + kElements; ++index) {
            if (IsClose(actual[index], expected[index])) {
                continue;
            }
            if (result.mismatched++ == 0) {
                result.first_mismatch = index;
            }
            ++result.mismatched_per_block[block];
        }
    }
    return result;
}

[[nodiscard]] constexpr std::uint64_t Fnv1a(const std::span<const std::uint32_t> words) {
    std::uint64_t hash{14695981039346656037ull};
    for (const std::uint32_t word : words) {
        hash = (hash ^ word) * 1099511628211ull;
    }
    return hash;
}

template <class T, class Format>
void PrintArray(const char* const name, const std::vector<T>& values, const Format& print_value) {
    std::printf(",\"%s\":[", name);
    for (std::size_t index{0}; index < values.size(); ++index) {
        std::printf("%s", index == 0 ? "" : ",");
        print_value(values[index]);
    }
    std::printf("]");
}

void PrintOutput(const char* const name, const Comparison& comparison, const Words& raw, const std::uint32_t blocks) {
    constexpr std::size_t kShownWords{4};
    const auto print_count = [](const std::size_t value) { std::printf("%zu", value); };
    const auto print_float = [](const float value) { std::printf("\"%g\"", value); };
    std::printf(R"(,"%s":{"mismatched":%zu,"first_bad":%zu)", name, comparison.mismatched, comparison.first_mismatch);
    PrintArray("mismatched_per_block", comparison.mismatched_per_block, print_count);
    PrintArray("first_value_per_block", comparison.first_value_per_block, print_float);
    PrintArray("expected_first_value_per_block", comparison.first_expected_per_block, print_float);
    std::printf(",\"raw_first_words_per_block\":[");
    for (std::size_t block{0}; block < blocks; ++block) {
        const std::size_t first{block * raw.size() / blocks};
        std::printf("%s[", block == 0 ? "" : ",");
        for (std::size_t word{0}; word < kShownWords; ++word) {
            std::printf("%s\"%08x\"", word == 0 ? "" : ",", raw[first + word]);
        }
        std::printf("]");
    }
    std::printf(R"(],"words":%zu,"fnv":"%016llx"})", raw.size(), static_cast<unsigned long long>(Fnv1a(raw)));
}

[[nodiscard]] std::uint32_t Bfp8TileBytes() { return static_cast<std::uint32_t>(tile_size(DataFormat::Bfp8_b)); }

[[nodiscard]] std::uint32_t Address(const Buffer& buffer) { return static_cast<std::uint32_t>(buffer->address()); }

[[nodiscard]] Buffers AllocateBuffers(
    const Device& device, const std::uint32_t blocks, const std::uint32_t out0_tile_bytes) {
    const auto allocate = [&device](const std::uint32_t bytes) {
        return distributed::MeshBuffer::create(
            distributed::ReplicatedBufferConfig{.size = bytes},
            distributed::DeviceLocalBufferConfig{.page_size = bytes, .buffer_type = BufferType::DRAM},
            device.get());
    };
    return Buffers{
        .in0 = allocate(blocks * Bfp8TileBytes()),
        .in1 = allocate(blocks * kFloat16TileBytes),
        .in2 = allocate(blocks * kFloat16TileBytes),
        .out0 = allocate(blocks * out0_tile_bytes),
        .out1 = allocate(blocks * Bfp8TileBytes())};
}

[[nodiscard]] Program BuildProgram(
    const Options& options, const Config& config, const Buffers& buffers, const std::uint32_t out0_tile_bytes) {
    const std::uint32_t blocks{options.blocks};
    Program program{CreateProgram()};
    const auto create_cb = [&program, blocks](
                               const std::uint32_t id, const DataFormat format, const std::uint32_t tile_bytes) {
        CreateCircularBuffer(
            program, kCore, CircularBufferConfig(blocks * tile_bytes, {{id, format}}).set_page_size(id, tile_bytes));
    };
    create_cb(0, DataFormat::Bfp8_b, Bfp8TileBytes());
    create_cb(1, DataFormat::Float16_b, kFloat16TileBytes);
    create_cb(2, DataFormat::Float16_b, kFloat16TileBytes);
    create_cb(16, config.fp32_dest_acc ? DataFormat::Float32 : DataFormat::Float16_b, out0_tile_bytes);
    create_cb(17, DataFormat::Bfp8_b, Bfp8TileBytes());

    const auto flag = [](const bool value) { return std::string{value ? "1" : "0"}; };
    const std::map<std::string, std::string> defines{
        {"LOAD_BUF2_DATA", "1"},
        {"EXPLICIT_RECONFIG", flag(config.explicit_reconfig)},
        {"SPLIT_SRC_RECONFIG", flag(config.split)},
        {"BLOCK_COPY", flag(config.block_copy)},
        {"L1_ACC", "0"}};
    const auto reader = CreateKernel(
        program,
        "tests/tt_metal/tt_metal/test_kernels/dataflow/reader_binary.cpp",
        kCore,
        DataMovementConfig{
            .processor = DataMovementProcessor::RISCV_1, .noc = NOC::RISCV_1_default, .defines = defines});
    const auto writer = CreateKernel(
        program,
        "tests/tt_metal/tt_metal/test_kernels/dataflow/writer_binary.cpp",
        kCore,
        DataMovementConfig{.processor = DataMovementProcessor::RISCV_0, .noc = NOC::RISCV_0_default});
    const auto compute = CreateKernel(
        program,
        options.kernel_dir + "/" + options.kernel_file,
        kCore,
        ComputeConfig{
            .fp32_dest_acc_en = config.fp32_dest_acc, .dst_full_sync_en = config.dst_full_sync, .defines = defines});

    constexpr std::uint32_t kBank{0};
    constexpr std::uint32_t kTilesPerBlock{1};
    SetRuntimeArgs(program, compute, kCore, {blocks, kTilesPerBlock});
    SetRuntimeArgs(
        program,
        reader,
        kCore,
        {Address(buffers.in0), kBank, Address(buffers.in1), kBank, blocks, Address(buffers.in2), kBank});
    SetRuntimeArgs(
        program,
        writer,
        kCore,
        {Address(buffers.out0), kBank, 16u, Address(buffers.out1), kBank, 17u, blocks, kTilesPerBlock});
    return program;
}

[[nodiscard]] Stimuli MakeStimuli(const std::uint32_t blocks, const bool distinct) {
    const std::size_t count{static_cast<std::size_t>(blocks) * kElements};
    Stimuli stimuli{
        .in0 = std::vector<float>(count, 1.0f),
        .in1 = std::vector<float>(count, 127.0f),
        .in2 = std::vector<float>(count, 0.0078125f),
        .expected = std::vector<float>(count)};
    for (std::size_t index{0}; index < count; ++index) {
        if (distinct) {
            const std::size_t block{index / kElements};
            stimuli.in1[index] = 16.0f * static_cast<float>(block + 1);
        }
        stimuli.expected[index] = stimuli.in0[index] + stimuli.in1[index] + stimuli.in2[index];
    }
    return stimuli;
}

[[nodiscard]] Words PackFloat16b(const std::span<const float> values) {
    Words words(values.size() / 2);
    for (std::size_t index{0}; index < words.size(); ++index) {
        const std::uint32_t low{std::bit_cast<std::uint32_t>(values[2 * index]) >> 16};
        const std::uint32_t high{std::bit_cast<std::uint32_t>(values[2 * index + 1]) & 0xFFFF0000u};
        words[index] = low | high;
    }
    return words;
}

[[nodiscard]] std::vector<float> UnpackOut0(const Words& raw, const bool is_float32, const std::size_t count) {
    std::vector<float> values(count);
    for (std::size_t index{0}; index < count; ++index) {
        const std::uint32_t bits{is_float32 ? raw[index] : ((raw[index / 2] >> (16 * (index % 2))) & 0xFFFFu) << 16};
        values[index] = std::bit_cast<float>(bits);
    }
    return values;
}

void DumpIfRequested(const Words& raw, const int config_index) {
    const char* const prefix{std::getenv("REPRO_DUMP")};
    if (prefix == nullptr) {
        return;
    }
    const std::string path{std::string{prefix} + "." + std::to_string(config_index)};
    std::FILE* const file{std::fopen(path.c_str(), "wb")};
    if (file == nullptr || std::fwrite(raw.data(), sizeof(std::uint32_t), raw.size(), file) != raw.size()) {
        std::fprintf(stderr, "cannot write %s\n", path.c_str());
        std::exit(2);
    }
    std::fclose(file);
}

[[nodiscard]] bool RunConfig(const Device& device, const Options& options, const int config_index) {
    const Config config{MakeConfig(config_index)};
    const std::uint32_t blocks{options.blocks};
    const std::uint32_t out0_tile_bytes{config.fp32_dest_acc ? kFloat32TileBytes : kFloat16TileBytes};
    const Buffers buffers{AllocateBuffers(device, blocks, out0_tile_bytes)};
    const Stimuli stimuli{MakeStimuli(blocks, options.distinct)};

    auto& queue = device->mesh_command_queue();
    const auto write = [&queue](Buffer buffer, const Words& words) {
        distributed::EnqueueWriteMeshBuffer(queue, buffer, words, true);
    };
    write(buffers.out0, Words(blocks * out0_tile_bytes / sizeof(std::uint32_t), kUnwrittenWord));
    write(buffers.out1, Words(blocks * Bfp8TileBytes() / sizeof(std::uint32_t), kUnwrittenWord));
    write(buffers.in0, pack_as_bfp8_tiles(ttsl::make_const_span(stimuli.in0), true, false));
    write(buffers.in1, PackFloat16b(stimuli.in1));
    write(buffers.in2, PackFloat16b(stimuli.in2));

    distributed::MeshWorkload workload;
    workload.add_program(
        distributed::MeshCoordinateRange(device->shape()), BuildProgram(options, config, buffers, out0_tile_bytes));
    distributed::EnqueueMeshWorkload(queue, workload, false);
    distributed::Finish(queue);

    const auto read = [&queue](Buffer buffer) {
        Words words;
        distributed::EnqueueReadMeshBuffer(queue, words, buffer, true);
        return words;
    };
    const Words raw0{read(buffers.out0)};
    const Words raw1{read(buffers.out1)};
    DumpIfRequested(raw0, config_index);

    const Comparison out0{
        Compare(UnpackOut0(raw0, config.fp32_dest_acc, stimuli.expected.size()), stimuli.expected, blocks)};
    const Comparison out1{Compare(unpack_bfp8_tiles_into_float_vec(raw1, true, false), stimuli.expected, blocks)};
    const bool pass{out0.mismatched == 0 && out1.mismatched == 0};
    std::printf(
        "{\"kernel\":\"%s\",\"blocks\":%u,\"config\":%d,\"explicit\":%d,\"split\":%d,\"fp32_dest_acc\":%d,"
        "\"block_copy\":%d,\"dst_full_sync\":%d,\"distinct\":%d,\"pass\":%s",
        options.kernel_file.c_str(),
        blocks,
        config_index,
        config.explicit_reconfig,
        config.split,
        config.fp32_dest_acc,
        config.block_copy,
        config.dst_full_sync,
        options.distinct,
        pass ? "true" : "false");
    PrintOutput("out0_cb16", out0, raw0, blocks);
    PrintOutput("out1_cb17", out1, raw1, blocks);
    std::printf("}\n");
    std::fflush(stdout);
    return pass;
}

}  // namespace

int main(const int argc, const char* const* const argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: reconfig_repro KERNEL_DIR KERNEL_FILE BLOCKS [CONFIG|all] [distinct]\n");
        return 2;
    }
    const Options options{
        .kernel_dir = argv[1],
        .kernel_file = argv[2],
        .blocks = static_cast<std::uint32_t>(std::atoi(argv[3])),
        .distinct = argc > 5};
    const std::string_view selection{argc > 4 ? argv[4] : "all"};
    const bool run_all{selection == "all"};
    const int first{run_all ? 0 : std::atoi(argv[4])};
    const int last{run_all ? kConfigCount : first + 1};

    const Device device{distributed::MeshDevice::create_unit_mesh(0)};
    int failed{0};
    for (int index{first}; index < last; ++index) {
        failed += RunConfig(device, options, index) ? 0 : 1;
    }
    device->close();
    return failed == 0 ? 0 : 1;
}
