# tt-kernel-lint

Static analyzer for TT-Metal compute kernels, based on Clang and LLVM.

The project combines TT-Metal's captured compiler commands with Clang to analyze
kernel code without running it on a device. `tt-kernel-lint` compiles each kernel to
LLVM IR and checks, on Wormhole and Blackhole, the configuration of the units, the
tiles that a thread holds, shared SFPU registers, and assertions of the library.

## Clone

```bash
git clone --branch demo --recurse-submodules https://github.com/ke1rro/tt-kernel-lint.git
cd tt-kernel-lint
```

## Build

Requires CMake 4 or newer, Ninja, and the Clang/LLVM 20 development packages.
These commands use the Ubuntu LLVM installation at `/usr/lib/llvm-20`.

Build the analysis tools:

```bash
cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=clang++-20 -DCMAKE_PREFIX_PATH=/usr/lib/llvm-20
cmake --build build --target tt-kernel-lint -j4
```

To also build the tile-add host executable, install TT-Metal's
[build dependencies](tt-metal/INSTALLING.md) and SFPI 7.90.0, build 1068, at
`/opt/tenstorrent/sfpi`. Both are already set up on the demo VM.

```bash
cmake -S . -B build -DBUILD_KERNELS=ON -DTT_USE_SYSTEM_SFPI=ON
cmake --build build --target example_kernel -j4
```

Build the Wormhole simulator if it is not already available. This requires
Python 3.9 or newer and a C++20-capable `g++`:

```bash
cd ttsim
./make.py src/_out/release_wh/libttsim.so
cp ../tt-metal/tt_metal/soc_descriptors/wormhole_b0_80_arch.yaml src/_out/release_wh/soc_descriptor.yaml
cd ..
```

## Demo run on example kernel

We prepared kernel for adding two tiles A and B.

A is filed with random numbers from 0.0 to 1.0 and B is filled with constants in our case 1.0. The kernel adds A and B and writes the result to A.

On the prepared VM, load the simulator settings and run the kernel:

```bash
source .env
./build/example_kernel
```

To demonstrate the missing initializer check, open the compute kernel:

```cpp
// Tell the SFPU that we will be using circular buffers c_in0, c_in1 and c_out0
    // to perform the computation.
    compute_kernel_hw_startup(cb_in0, cb_in1, cb_out0);
    // And we are going to add tiles. This function is only called if we ever need to
    // switch operation to something else. Since we are only adding tiles, this function
    // is only called once.
    add_init(cb_in0, cb_in1);

    cb_wait_front(cb_in0, 1);
    cb_wait_front(cb_in1, 1);
```

Comment out `add_init(cb_in0, cb_in1);` and run the checker.

```bash
source .env
./build/example_kernel
./build/tt-kernel-lint --input-log "$TTKL_INPUT_LOG" --role math
```

## Check a kernel against the library contracts

`tt-kernel-lint` follows the hardware state on every path of a kernel. It needs no
device. To write a log, run any TT-Metal
program with these variables. The second one compiles all kernels again, because
kernels from the cache do not appear in the log. The checker reads generated files
from the cache, so keep it:

```bash
export TT_METAL_LOG_KERNELS_COMPILE_COMMANDS=1
export TT_METAL_FORCE_JIT_COMPILE=1
./your_program > jit.log 2>&1
./build/tt-kernel-lint --input-log jit.log
```

`--kernel=NAME` and `--role=unpack|math|pack` select a part of the log. Without
`add_init`, the example kernel gives:

```text
.../add_compute.cpp:33:5: error: OperationFpuEltwiseBinary is used, but nothing is initialized [operation-not-initialized]
    add_tiles(cb_in0, cb_in1, 0, 0, dst_reg);
    ^
note: suggestion: Call the init function of the operation after the last init of another operation.
add_compute/8174652301937721 math wormhole: violation (configuration: violation, windows: satisfied, shared-registers: satisfied, assertions: satisfied)
```

| Level   | Meaning                                                                                             |
| ------- | --------------------------------------------------------------------------------------------------- |
| error   | a rule is broken that the hardware or the library relies on, at least on some path                  |
| warning | a rule is broken, but the kernel may still compute the right result. A note says when it matters    |
| remark  | the tool cannot decide something or does not cover some code. Only counted, `--verbose` prints them |

| Exit status | Meaning                                                                                         |
| ----------- | ----------------------------------------------------------------------------------------------- |
| 0           | every rule holds, if the contracts are right                                                    |
| 1           | there is an error                                                                               |
| 2           | a kernel could not be analyzed, or the command line is wrong                                    |
| 3           | there is no error, but something is not proven: a warning, a remark, or an error that is hidden |

Status 3 is not a success. Most unpack and pack threads give it, because assertions
of the library depend on circular buffers that the host sets up. If a log has several
threads, the status is the first of 1, 2, 3 and 0 that occurs, and the last line
counts the threads that were not analyzed.

The program can also run the host program itself. It then captures the JIT commands
and the generated files, and needs neither the variable nor a log:

```bash
./build/tt-kernel-lint -- ./host_program                 # capture and check
./build/tt-kernel-lint capture -o my-capture -- ./host_program
./build/tt-kernel-lint check -o my-capture add_compute.cpp
```

The default directory is `.ttkl-capture`. A capture replaces the earlier one there.
`check` accepts source files of kernels as a filter.

| Option                                          | Use                                                                                         |
| ----------------------------------------------- | ------------------------------------------------------------------------------------------- |
| `--warnings-as-errors=GLOBS`                    | give status 1 for warnings of these rules, for example `'*'` in strict CI                   |
| `--checks=GLOBS`                                | print only these rules, for example `'-window-*'`. Never gives status 0                     |
| `--list-checks`, `--explain=ID`                 | list the rules, or explain one                                                              |
| `--config-file`, `--no-config`, `--dump-config` | choose, ignore or print the settings. By default the nearest `.tt-kernel-lint.yaml` is read |
| `--format=json`                                 | one JSON object for each thread, with every finding, verdict and severity                   |
| `--format=sarif`                                | one SARIF 2.1.0 log for editors and code scanning                                           |
| `--parse-only`                                  | only translate and parse, with `--print-translation` or `--ast-dump-filter`                 |

- [Diagnostics](docs/development/production-readiness/DIAGNOSTICS.md)
- [Supported properties](docs/development/production-readiness/SUPPORTED_PROPERTIES.md)
- [Known limitations](docs/development/production-readiness/KNOWN_LIMITATIONS.md)
- [Validation report](docs/development/production-readiness/VALIDATION_REPORT.md)
- [Production readiness](docs/development/production-readiness/PRODUCTION_READINESS_REPORT.md)
- [Benchmark results](docs/development/production-readiness/BENCHMARK_RESULTS.md)
- [How to write contracts](docs/development/production-readiness/CONTRACT_DEVELOPER_GUIDE.md)
- [Architecture](docs/development/production-readiness/ARCHITECTURE.md)
