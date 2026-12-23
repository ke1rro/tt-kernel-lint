"""Compile and link a TRISC translation unit from the unmodified TT-Metal sources.

CIRCULAR_BUFFERS holds one descriptor per buffer: L1 format, register format, faces,
partial face, face rows, narrow, tile rows, tile columns, face rows per tile, face
columns per tile, page size in 16-byte units. The values follow
tt_metal/impl/data_format/tile.cpp, where a tile shorter than 32 rows is a partial-face
tile.
"""

import os
import subprocess

THREADS = {"unpack": 0, "math": 1, "pack": 2}
CIRCULAR_BUFFERS = {
    "base": (5, 5, 4, 0, 16, 0, 32, 32, 2, 2, 128),
    "same_family_format": (6, 6, 4, 0, 16, 0, 32, 32, 2, 2, 68),
    "l1_format": (6, 5, 4, 0, 16, 0, 32, 32, 2, 2, 68),
    "num_faces": (5, 5, 2, 1, 16, 0, 16, 32, 1, 2, 64),
    "face_r_dim": (5, 5, 2, 1, 8, 0, 8, 32, 1, 2, 32),
    "one_face": (5, 5, 1, 1, 16, 0, 16, 16, 1, 1, 32),
    "page_size": (5, 5, 4, 0, 16, 0, 32, 32, 2, 2, 160),
    "narrow": (5, 5, 2, 0, 16, 1, 32, 16, 2, 1, 64),
    "float32": (0, 0, 4, 0, 16, 0, 32, 32, 2, 2, 256),
    "uint8": (30, 30, 4, 0, 16, 0, 32, 32, 2, 2, 64),
    "int8": (14, 14, 4, 0, 16, 0, 32, 32, 2, 2, 64),
    "float16_a": (1, 1, 4, 0, 16, 0, 32, 32, 2, 2, 128),
    "bfp8_two_faces": (6, 6, 2, 1, 16, 0, 16, 32, 1, 2, 34),
    "bfp8_short_faces": (6, 6, 2, 1, 8, 0, 8, 32, 1, 2, 17),
}
COLUMNS = [
    "src_format",
    "dst_format",
    "tile_num_faces",
    "partial_face",
    "tile_face_r_dim",
    "narrow_tile",
    "tile_r_dim",
    "tile_c_dim",
    "num_faces_r_dim",
    "num_faces_c_dim",
]

LINKER_SCRIPT = """
SECTIONS {
  . = 0x00100000;
  .text : { KEEP(*(.text.case_*)) *(.start) *(.text*) *(.rodata*) *(.srodata*) }
  . = 0xFFB00000;
  .data : { *(.data*) *(.sdata*) }
  __global_pointer$ = . + 0x400;
  .bss : { *(.sbss*) *(.bss*) *(COMMON) }
  /DISCARD/ : { *(.comment) *(.riscv.attributes) *(.note*) *(.gnu.phoenix*) *(.phdrs) }
}
__instrn_buffer = 0xFFE40000;
__kernel_data_lma = 0; __ldm_bss_start = 0; __ldm_bss_end = 0;
__ldm_data_start = 0; __ldm_data_end = 0;
"""

PRELUDE = """
#include "api/compute/common.h"
#include "sanitizer/api.h"
{includes}
CBInterface cb_interface[NUM_CIRCULAR_BUFFERS] __attribute__((used));
namespace ckernel {{
uint32_t cfg_state_id __attribute__((used));
uint32_t dest_offset_id __attribute__((used));
}}
extern "C" void wzerorange(uint32_t* first, uint32_t* const last) {{
    while (first != last) *first++ = 0;
}}
void l1_to_local_mem_copy(
    uint32_t* const, uint32_t tt_l1_ptr* const, const L1WordCount) {{}}
#define MARK(n) (*reinterpret_cast<volatile uint32_t*>(0xFFF80000) = (n))
#define CASE extern "C" [[gnu::noinline, gnu::used]] void
CASE harness_reset() {{
    constexpr uint16_t kPageSizes[]{{{page_sizes}}};
    for (uint32_t id{{0}}; id < {count}; ++id) {{
        auto& cb{{get_local_cb_interface(id)}};
        cb.fifo_page_size = kPageSizes[id];
        cb.fifo_limit = 0x8000; cb.fifo_size = 0x4000; cb.fifo_num_pages = 16;
        cb.fifo_rd_ptr = 0x4000; cb.fifo_wr_ptr = 0x4000; cb.fifo_wr_tile_ptr = 0;
    }}
    SAN_HOOK(thread_init());
}}
void kernel_main() {{}}
"""


def descriptors(fp32_dest, unpack_to_dest):
    rows = list(CIRCULAR_BUFFERS.values())
    text = ["#pragma once", '#include "llk_defs.h"']
    for side in ("unpack", "pack"):
        for index, name in enumerate(COLUMNS):
            values = ",".join(str(row[index]) for row in rows)
            text.append(f"constexpr uint8_t {side}_{name}[{len(rows)}] = {{{values}}};")
        sizes = ",".join(str(row[-1] * 16) for row in rows)
        text.append(f"constexpr uint16_t {side}_tile_size[{len(rows)}] = {{{sizes}}};")
    text += [
        f"constexpr bool DST_ACCUM_MODE = {str(fp32_dest).lower()};",
        "#define DST_SYNC_MODE DstSync::SyncHalf",
        f"constexpr bool UnpackToDestEn = {str(unpack_to_dest).lower()};",
        "constexpr ckernel::MathFidelity MATH_FIDELITY = "
        "static_cast<ckernel::MathFidelity>(4);",
        "constexpr bool APPROX = false;",
    ]
    return "\n".join(text) + "\n"


def include_flags(metal, sfpi, arch):
    tt, llk = metal / "tt_metal", metal / "tt_metal/tt-llk"
    kernel_dir, llk_dir = (
        ("wormhole_b0", "tt_llk_wormhole_b0")
        if arch == "wormhole"
        else ("blackhole", "tt_llk_blackhole")
    )
    internal = tt / "hw/inc/internal/tt-1xx"
    paths = [
        tt / f"hw/ckernels/{kernel_dir}/metal/common",
        tt / f"hw/ckernels/{kernel_dir}/metal/llk_io",
        internal,
        internal / arch,
        internal
        / arch
        / ("wormhole_b0_defines" if arch == "wormhole" else "blackhole_defines"),
        internal / arch / "noc",
        llk / llk_dir / "common/inc",
        llk / llk_dir / "llk_lib",
    ]
    paths += [llk / llk_dir / "llk_lib/hal"] if arch == "blackhole" else []
    paths += [
        tt / f"hw/ckernels/{kernel_dir}/metal/llk_api",
        tt / f"hw/ckernels/{kernel_dir}/metal/llk_api/llk_sfpu",
        tt / "hw/firmware/src/tt-1xx",
        metal,
        metal / "ttnn",
        metal / "ttnn/cpp",
        tt,
        tt / "hw/inc",
        llk / "common",
        llk / "tools/include",
        tt / "hostdevcommon/api",
        tt / "api",
        sfpi / "include",
    ]
    return [f"-I{path}" for path in paths]


def build(
    metal,
    sfpi,
    arch,
    thread,
    body,
    workdir,
    includes=(),
    fp32_dest=False,
    unpack_to_dest=False,
    sanitizer=True,
    asserts=True,
    link=True,
    extra_flags=(),
):
    """Return (elf path or None, compiler diagnostics)."""
    workdir.mkdir(parents=True, exist_ok=True)
    prelude = PRELUDE.format(
        includes="\n".join(f'#include "{i}"' for i in includes),
        count=len(CIRCULAR_BUFFERS),
        page_sizes=",".join(str(r[-1]) for r in CIRCULAR_BUFFERS.values()),
    )
    if not sanitizer:
        prelude = prelude.replace("SAN_HOOK(thread_init());", "")
    (workdir / f"chlkc_{thread}.cpp").write_text(prelude + body)
    (workdir / "chlkc_descriptors.h").write_text(descriptors(fp32_dest, unpack_to_dest))
    (workdir / "defines_generated.h").write_text("")
    (workdir / "kernel.ld").write_text(LINKER_SCRIPT)
    short, index = thread.upper(), THREADS[thread]
    flags = [
        f"-mcpu=tt-{'wh' if arch == 'wormhole' else 'bh'}-tensix",
        "-O3",
        "-std=c++17",
        "-ftt-nttp",
        "-ftt-constinit",
        "-ftt-consteval",
        "-ftt-no-dyninit",
        "-ffast-math",
        "-fno-finite-math-only",
        "-fsigned-zeros",
        "-fno-associative-math",
        "-fno-exceptions",
        "-fno-rtti",
        "-fno-use-cxa-atexit",
        "-mno-tt-fix-whbhebreak",
        "-g",
        "--param=min-pagesize=0",
        "-fno-crossjumping",
        "-fno-tree-tail-merge",
        "-ffunction-sections",
        "-w",
        f"-DARCH_{arch.upper()}",
        "-DTENSIX_FIRMWARE",
        "-DLOCAL_MEM_EN=0",
        "-DKERNEL_BUILD",
        "-DDISPATCH_MESSAGE_ADDR=0",
        "-DPROGRAMMABLE_CORE_TYPE=0",
        "-DNUM_DRAM_BANKS=12",
        "-DNUM_L1_BANKS=64",
        "-DLOG_BASE_2_OF_NUM_DRAM_BANKS=4",
        "-DLOG_BASE_2_OF_NUM_L1_BANKS=6",
        "-DPCIE_NOC_X=0",
        "-DPCIE_NOC_Y=3",
        f"-DCOMPILE_FOR_TRISC={index}",
        f"-DPROCESSOR_INDEX={index + 2}",
        f"-DUCK_CHLKC_{short}",
        f"-DTRISC_{short}",
        f"-DNAMESPACE=chlkc_{thread}",
    ]
    flags += ["-DENABLE_LLK_ASSERT", "-DENABLE_LLK_ASSERT_ONLY"] if asserts else []
    flags += ["-DLLK_SAN_ENABLE"] if sanitizer else []
    flags += extra_flags
    compiler = sfpi / "compiler/bin/riscv-tt-elf-g++"
    environment = {
        k: v
        for k, v in os.environ.items()
        if k not in ("LD_LIBRARY_PATH", "TT_METAL_HOME", "PYTHONPATH")
    }
    source = metal / "tt_metal/hw/firmware/src/tt-1xx/trisck.cc"
    compiled = subprocess.run(
        [
            compiler,
            *flags,
            f"-I{workdir}",
            *include_flags(metal, sfpi, arch),
            "-c",
            source,
            "-o",
            workdir / "kernel.o",
        ],
        capture_output=True,
        text=True,
        env=environment,
    )
    if compiled.returncode or not link:
        return (
            workdir / "kernel.o" if not compiled.returncode else None
        ), compiled.stderr
    elf = workdir / "kernel.elf"
    linked = subprocess.run(
        [
            compiler,
            *flags,
            "-nostartfiles",
            "-Wl,-T," + str(workdir / "kernel.ld"),
            "-Wl,--gc-sections",
            "-Wl,-e,harness_reset",
            "-Wl,--no-warn-rwx-segments",
            "-Wl,-z,max-page-size=16",
            workdir / "kernel.o",
            "-o",
            elf,
        ],
        capture_output=True,
        text=True,
        env=environment,
    )
    return (elf if not linked.returncode else None), compiled.stderr + linked.stderr
