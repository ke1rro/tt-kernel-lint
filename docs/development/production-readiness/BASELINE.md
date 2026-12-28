# Baseline

> Measured at `d591f0b` and earlier. The programs that this page names were replaced by `tt-kernel-lint`, see [LEGACY_RETIREMENT.md](LEGACY_RETIREMENT.md).

State of both checkers before the port, measured on 2026-12-24 at commit `b503b63`. The production code at that commit equals `main` (`4316f5f`) except for the unused header `hardware_effect.hpp`. All numbers come from [`tests/baseline/baseline.json`](../../../tests/baseline/baseline.json), which [`record.py`](../../../tests/baseline/record.py) writes.

**Versions.** TT-Metal `07fac6de536e`, SFPI 7.90.0 build 1068, LLVM and Clang 20.1.8, CMake 4.2.3, Ninja 1.10.1, GoogleTest 1.17.0, Python 3.10.19, Ubuntu 22.04.

## Tests

All 8 CTest entries pass: 86 C++ tests with none skipped, three Python test files, and the labelled kernels with `tt-init-check`. The C++ tests did not compile with GoogleTest 1.17.0 before commit `d591f0b`, because four assertions used an `llvm::Expected` without a cast.

## TTNN corpus

A context is one thread of one compiled kernel variant.

| Checker         | Architecture | Contexts | Violated | Undecided | Satisfied | Failed | Violated checks | Undecided checks |
| --------------- | ------------ | -------- | -------- | --------- | --------- | ------ | --------------- | ---------------- |
| `tt-init-check` | Wormhole     | 489      | 100      | 2         | 364       | 23     | 170             | 2                |
| prototype       | Wormhole     | 489      | 26       | 348       | 115       | 0      | 74              | 4,914            |
| prototype       | Blackhole    | 483      | 29       | 356       | 98        | 0      | 76              | 4,798            |

These are answers of the checkers, not confirmed defects. `tt-init-check` does not support Blackhole. Its 23 failures are all MATH threads of the five `eltwise_binary_sfpu_*_bcast` kernels, where Clang rejects a call in `gcd.h` and `lcm.h`.

## Labelled kernels

83 kernels with 3 threads each. A thread labelled "violated" must be reported, and a thread labelled "ok" must not be.

| Checker         | Architecture | Violated: found | Violated: undecided | Violated: missed | Ok: reported | Ok: undecided | Ok: satisfied |
| --------------- | ------------ | --------------- | ------------------- | ---------------- | ------------ | ------------- | ------------- |
| `tt-init-check` | Wormhole     | 23              | 1                   | 22               | 25           | 2             | 176           |
| prototype       | Wormhole     | 45              | 1                   | 0                | 2            | 147           | 54            |
| prototype       | Blackhole    | 43              | 1                   | 0                | 2            | 147           | 56            |

Every difference has a reason in [`exceptions.json`](../../../tests/contract/exceptions.json). 81 of the 83 kernels come from the prototype's own evaluation, so the table does not predict how it does on new kernels. No label rests on a run on Wormhole hardware.

## Time and memory

Each context runs in its own process. Seconds are wall time, memory is peak resident memory.

| Checker         | Architecture | Jobs | Contexts | Median | 95th percentile | Maximum | Median memory | Maximum memory |
| --------------- | ------------ | ---- | -------- | ------ | --------------- | ------- | ------------- | -------------- |
| `tt-init-check` | Wormhole     | 24   | 489      | 0.85 s | 1.37 s          | 1.80 s  | 115 MiB       | 138 MiB        |
| `tt-init-check` | Wormhole     | 1    | 51       | 1.07 s | 1.72 s          | 2.06 s  | 114 MiB       | 137 MiB        |
| prototype       | Wormhole     | 24   | 489      | 1.41 s | 2.42 s          | 4.50 s  | 139 MiB       | 172 MiB        |
| prototype       | Wormhole     | 1    | 51       | 1.50 s | 2.10 s          | 2.30 s  | 138 MiB       | 165 MiB        |
| prototype       | Blackhole    | 24   | 483      | 1.33 s | 2.18 s          | 2.84 s  | 139 MiB       | 172 MiB        |
| prototype       | Blackhole    | 1    | 51       | 1.22 s | 2.03 s          | 2.27 s  | 139 MiB       | 167 MiB        |

The times are rough. Other work ran on the 96-thread server, with a load of 27 to 34 at the start, and the medians of an earlier run in the same hour differed by 5% to 27%. Measure both sides again, side by side, before claiming a change in speed. The verdict counts of both runs were equal, and the maximum memory differed by less than 1%.

## Repeat it

```bash
python3 scripts/environment/setup.py   # prints two variables, export them
export PATH=$PWD/.venv/bin:$PATH
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DTTKL_BUILD_TESTS=ON \
  -DCMAKE_C_COMPILER=clang-20 -DCMAKE_CXX_COMPILER=clang++-20
cmake --build build
python3 tests/corpus/unpack.py corpus --suite ttnn
python3 tests/corpus/unpack.py sample --suite ttnn --part 1/10
python3 tests/baseline/record.py build corpus sample --prototype UVC --jobs 24
```

`UVC` is the executable built from `docs/research/unified-verification/prototypes/contract`. To compare a new checker with the stored answers of the prototype:

```bash
python3 tests/contract/run_corpus.py corpus/manifest.json answers.jsonl --suite ttnn \
  --backend contract --executable build/tt-contract-check \
  --expect tests/baseline/prototype-ttnn.jsonl.xz
```
