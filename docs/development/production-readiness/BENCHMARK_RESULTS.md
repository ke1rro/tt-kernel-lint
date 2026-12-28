# Benchmark results

This page compares the time and memory of `tt-contract-check` before and after this branch. The question is what the new rules cost for each JIT context.

## Setup

| Item          | Value                                                                                                                                                   |
| ------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Before        | `c83876a`, the head of `feat/unified-verification`                                                                                                      |
| After         | `2c3f8d5`, the revision of the final campaign                                                                                                           |
| Other checker | `tt-init-check` of `2c3f8d5`. It checks far fewer rules, and only Wormhole                                                                              |
| Input         | the TTNN corpus, 489 Wormhole and 483 Blackhole contexts                                                                                                |
| Machine       | AMD EPYC 7352, 96 hardware threads in the pod, release builds with Clang 20                                                                             |
| Method        | three rounds, the tools take turns, every second round in reverse order. `ttkl_measure` reads wall time, processor time and peak memory of each process |

A context is one process: start, parsing of the headers, lowering, attachment of the contracts, and analysis.

## One analysis at a time

20 contexts of each architecture, drawn at random with a fixed seed. Medians of the three rounds differ by at most 0.02 s.

| Tool            | Architecture | Median | 95th percentile | Peak memory, median | Peak memory, maximum |
| --------------- | ------------ | ------ | --------------- | ------------------- | -------------------- |
| `tt-init-check` | Wormhole     | 0.88 s | 1.47 s          | 115 MiB             | 130 MiB              |
| before          | Wormhole     | 1.16 s | 1.91 s          | 143 MiB             | 160 MiB              |
| after           | Wormhole     | 1.34 s | 2.11 s          | 153 MiB             | 172 MiB              |
| before          | Blackhole    | 1.12 s | 1.61 s          | 143 MiB             | 154 MiB              |
| after           | Blackhole    | 1.34 s | 1.88 s          | 153 MiB             | 165 MiB              |

## Whole corpus, 16 analyses at a time

| Tool            | Architecture | Median | 95th percentile | Maximum | Processor time of all contexts | Peak memory, maximum |
| --------------- | ------------ | ------ | --------------- | ------- | ------------------------------ | -------------------- |
| `tt-init-check` | Wormhole     | 0.85 s | 1.33 s          | 1.81 s  | 447 s                          | 138 MiB              |
| before          | Wormhole     | 1.15 s | 1.85 s          | 2.48 s  | 612 s                          | 173 MiB              |
| after           | Wormhole     | 1.34 s | 2.07 s          | 2.74 s  | 704 s                          | 185 MiB              |
| before          | Blackhole    | 1.12 s | 1.86 s          | 2.59 s  | 594 s                          | 174 MiB              |
| after           | Blackhole    | 1.29 s | 2.02 s          | 2.67 s  | 687 s                          | 186 MiB              |

Times are from the third round. Other work ran on the machine during the first round and a part of the second, and the Blackhole medians were up to 0.21 s higher there. Memory is the maximum of all rounds.

## Result

- One context takes 15% to 20% longer than before, and needs about 7% more memory.
- Every context of the corpus ended within 4 seconds, also in the disturbed rounds.
- Memory stays below 200 MiB for each process, so the number of parallel analyses is limited by processors and not by memory on usual machines.

These numbers are for the TTNN corpus. Generated kernels with many branches can take longer. The benchmark does not measure how the time grows with the size of a kernel.
