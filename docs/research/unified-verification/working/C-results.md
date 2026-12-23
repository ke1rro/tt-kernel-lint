# Track C results

Revisions: TT-Metal 07fac6de536, ttsim 3006b5c, SFPI 7.90.0, tt-kernel-lint 4316f5f. "Card" is a Blackhole p150b [E-bh].
"Simulator" is ttsim [E-sim]. No Wormhole silicon was available, so nothing here is Wormhole hardware evidence.

## How times were taken

| Number                            | Method                                                                                                                                        |
| --------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------- |
| Analyzer wall time, JIT wall time | `prototypes/corpus/measure.cpp`: `steady_clock` with a sequentially consistent thread fence before and after each read, around fork and wait4 |
| Compile and link time, section 9  | the same program, one process at a time, five repetitions                                                                                     |
| Simulated cycles                  | clock printed by ttsim at exit; no host clock is involved                                                                                     |
| Simulated kernel time, section 9  | ttsim clock at kernel entry and exit, from the trace; no host clock is involved                                                               |
| Probe suite totals in section 1   | Python `perf_counter`, unfenced, while another build was running. Not usable as a benchmark                                                   |
| `seconds` in run records          | Python `perf_counter`, unfenced, with parallel jobs. Bookkeeping only                                                                         |

## 1. Codex probes [E-host]

All 33 cases of docs/probe.py match docs/08 in outcome counts and named states, in three runs of three.
`results/C-probe-repro.json`. The historical CSV audit was not repeated because its input is not in the repository.

## 2. Tracing simulator [E-sim]

`prototypes/simtrace/ttsim-trace.patch`, enabled by `TTSIM_TRACE=FILE`. The patched and unpatched simulators give the same
result for example_kernel and for 32 reconfiguration programs, including a hash of every output word, and stop at the
same simulated clock (WH 4676 and 38848, BH 6729 and 39606).

**Attribution.** Each record carries the pc of the RISC-V instruction that caused the write, taken when the Tensix
instruction was pushed, and a call context from a shadow call stack. `attribute.py` finds the ELF by comparing recorded
instruction words with ELF text, then expands DWARF inline frames. No kernel change is needed, so the traced binary is
the binary that would run on the card. All 3583 executed kernel ELFs of the corpus matched every recorded word.

**Cross-check.** `check_marker.py` runs a copy of `reconfig_fixed.cpp` that stores `__LINE__` to a marker address before
each of its 36 calls. The line found from the pc equals the marker in all 1115 records that follow the first marker (613 on
WH, 502 on BH). Six records precede it. This covers one kernel and one configuration.

Limits: GPR writes by ADDDMAREG, MULDMAREG and RDCFG and LREG loads are not logged. The `old` value of a config word
comes from a shadow that starts at zero.

## 3. PACK reconfiguration defect

Class: **numerical failure caused by a protocol violation**. 32 configurations per cell; all three targets agree.

| Kernel                                     | Blocks | WH simulator | BH simulator | Card       |
| ------------------------------------------ | ------ | ------------ | ------------ | ---------- |
| upstream                                   | 1      | 32 pass      | 32 pass      | 32 pass    |
| upstream                                   | 2      | **0 pass**   | **0 pass**   | **0 pass** |
| upstream, distinct values                  | 3      | **0 pass**   | **0 pass**   | **0 pass** |
| `pack_reconfig_data_format(cb_out0)` added | 2      | 32 pass      | 32 pass      | 32 pass    |
| same, distinct values                      | 3      | 32 pass      | 32 pass      | 32 pass    |

The kernel packs to CB16, reconfigures the packer for CB17 (Bfp8_b), and never restores CB16's format. From block 2 on,
CB16 holds Bfp8_b bytes: the first word is `0x86868686`, read as -5.06e-35 where 128.008 is expected. CB17 is always
right. The upstream test uses one tile and therefore passes. Raw rows: `results/C-reconfig-repro.jsonl`.

The first 1088 bytes of every corrupted tile (one Bfp8_b tile) are equal on the card and the BH simulator. The rest is
whatever L1 held before. The number of wrong elements in block 3 differed between two card runs of the same matrix: 1024
in the first, 304 or 544 in the second. That fits correct values left in L1 by an earlier program, but the cause was not
tested. An output comparison is therefore a weaker oracle here than the configuration trace.

Threats: one kernel; the card run confirms Blackhole only; the simulator is not independent of vendor documentation.

## 4. What the existing checks report on it

| Kernel       | Blocks | Output | Sanitizer, print                                      | LLK_ASSERT, with or without sanitizer  |
| ------------ | ------ | ------ | ----------------------------------------------------- | -------------------------------------- |
| upstream     | 1      | right  | silent                                                | silent                                 |
| upstream     | 2      | wrong  | PACK InputFormat and OutputFormat differ, in 32 of 32 | stops in UNPACK at `copy_init(cb_in0)` |
| pack fixed   | 2      | right  | silent                                                | stops in UNPACK at `copy_init(cb_in0)` |
| unpack fixed | 2      | wrong  | PACK InputFormat and OutputFormat differ, in 32 of 32 | stops in PACK at `pack_block`          |
| both fixed   | 2      | right  | silent                                                | silent                                 |

WH and BH simulators agree in every row. Print rows cover 32 configurations, assert rows configuration 0 only.
**The card gives the same print results** \[E-bh\]: 32 of 32 configurations in every row, with the same two fields where a
report is listed. After its last configuration the `unpack fixed` run crashed with a segmentation fault in the host's
device print teardown (`~DPrintServer`). The crash is outside the kernel, and the next card run passed. Assert mode was
not run on the card, because LLK_ASSERT is an `ebreak` there and would leave a core halted.

- **The sanitizer catches this defect**, and names the field, the recorded reconfigure call and the failing call.
- **LLK_ASSERT finds a second violation in the same upstream kernel.** On block 2 `copy_init(cb_in0)` runs while srcA
  still has the format of the previous block. A reconfigure follows before any tile is unpacked, so no output is wrong.
  Class: API policy.
- The sanitizer is silent there by design: it compares operands at EXECUTE, not at INIT (Track A, case
  `init_operand_differs_from_configured_no_execute`). The two existing checks enforce different contracts.
- These asserts read the configuration registers back after `tensix_sync`. They compare hardware state with the intended
  state, which the sanitizer's recorded state cannot do, and they need no shadow memory.
- The sanitizer needs a report carrier. With `TT_METAL_LLK_SANITIZER=1` alone every TRISC build stops with `#error`.

## 5. Corpus [E-sim]

`prototypes/corpus/manifest.json`, one entry per (architecture, kernel, variant, role). Logs, traces and ELFs are under
`/home/user/ttkl-env/corpus/{wh,bh}/`. Every context was compiled by the JIT compiler during a simulator run.

| Architecture, suite | Programs | Did not finish | Contexts | Kernel sources |
| ------------------- | -------- | -------------- | -------- | -------------- |
| WH, TTNN operations | 163      | 23             | 489      | 56             |
| WH, unit_tests_llk  | 345      | 1              | 1638     | 26             |
| BH, TTNN operations | 163      | 0              | 483      | 57             |
| BH, unit_tests_llk  | 345      | 5              | 3156     | 65             |

- Every program that did not finish stopped on an instruction form that ttsim does not implement. On WH it is always
  `UNPACR` with zero_write2, which 32-bit unpacking to DEST needs. Their contexts are included, with `executed: false`.
- `executed: true` means that a program which compiled the context finished. It does not prove that this variant ran.
- "Finished" includes tests that skip the architecture: 151 on WH and 55 on BH. They compile no compute kernel.
- TTNN values were not checked against a reference. The gtests check their own outputs.
- Families covered: all eight broadcast forms of add, subtract and multiply; bf16, bf8, f32 and i32 operands; SFPU unary,
  binary and ternary; typecast; reductions; ema; cumulative operations; matmul; sdpa; conv; pooling; softmax; layer, batch,
  group and rms norm; tilize, untilize and transpose; topk; sort; moreh operations; dropout.
- Not covered: multi-device, sharded and fast-dispatch programs, and models.

## 6. Baseline findings of the unmodified analyzer [E-host]

`tt-init-check` at 4316f5f over the 2127 WH contexts, one process per context. `results/C-baseline-findings.jsonl` and
`results/C-baseline-summary.json`.

|                                                         | This corpus, TTNN   | Prior claim, TTNN  |
| ------------------------------------------------------- | ------------------- | ------------------ |
| Contexts                                                | 489                 | 363                |
| Findings                                                | 170 in 100 contexts | 154 in 70 contexts |
| Failed contexts                                         | 25                  | 19                 |
| A. broadcast through `chain.inl`                        | 58 (34%)            | 68 (44%)           |
| B. `reduce_helpers_compute.inl`                         | 40 (24%)            | 42 (27%)           |
| A and B together                                        | **58%**             | **71%**            |
| C. `unary_bcast` never uninitialised, binary_ng kernels | 55 (32%)            | 11 (7%)            |
| D. other                                                | 17 (10%)            | 33 (21%)           |

The LLK tests add 50 findings in 48 contexts and 17 failures (`fast_untilize_block` is marked unavailable on Wormhole).

- **The cause of A and B reproduces, the share does not.** For 86 of the 98 findings in A and B the trace of the same
  kernel and thread contains an LLK init called from outside the compute API: `llk_unpack_AB_init`,
  `llk_math_eltwise_binary_init`, `llk_unpack_AB_reduce_init` or `llk_math_reduce_init`. Six more are in a group_norm
  variant that was compiled but does not appear in the trace. The last six, all in B, are in kernels where only API
  inits ran, so the missing effect does not explain them.
- The share differs because this corpus has every broadcast form of three operations, which multiplies group C.
  Neither share estimates a rate for real programs.
- All 58 findings in A are labelled "definite", so the label says nothing about reliability here.
- 23 of the 25 failures are one Clang error: no match for `_llk_math_eltwise_binary_sfpu_params_`. This is the
  deduction difference between GCC and Clang that the prior work described for gcd and lcm.

Cost: median 0.90 s CPU and 112 MiB peak per context, at most 2.33 s and 139 MiB. Contexts ran 24 at a time, so CPU time
is meaningful and wall time is not reported.

## 7. Footprints from traces [E-sim, S]

`results/C-traced-footprints.json`: 101 functions on WH and 162 on BH whose names contain init, reconfig or configure and
that wrote something. All 3583 executed kernel ELFs matched every recorded instruction word.
`results/C-traced-questions.json` answers the four questions.

1. **`llk_math_reduce_uninit` writes nothing on either architecture.** `_llk_math_reduce_uninit_` has an empty body. The
   API call `reduce_uninit` does write: PACK resets the packer edge masks (`llk_pack_reduce_mask_clear`). UNPACK has no
   step. An "uninit" in the specification must therefore be per thread, and on MATH it is the identity.
2. **The single-operand unpack reconfigure writes face geometry only with `p_dim_stride_target::FACE_ROW_MAJOR`.** The
   record counts fit one shape write per call for all 28 WH and 246 BH srcA calls with that argument. No call with
   `IGNORE` wrote it. The hook receives
   face_r_dim, num_faces and tile_size in both cases and discards them (`StateDiscard`). After a FACE_ROW_MAJOR call the
   hardware geometry has changed and the sanitizer's record has not.
3. **Add, subtract and multiply inits write the same UNPACK state.** Every distinct write set seen for subtract (1) and
   multiply (2) is also seen for add (6), on both architectures. One UNPACK mode for all three is correct.
4. **A pack reconfigure writes more than its hook records, and records fields it does not always write.**
   - Written, not recorded: packer strides, `Dstacc`, `Exp_threshold`, dest read control, and on WH `L1_Dest_addr` of
     packers 1 to 3. All follow from the recorded formats and tile shape, so a contract can derive them.
   - Recorded, not always written: NumFaces and PartialFace reach a register only for Bfp formats
     (`Exp_section_size`, 48 of 486 traced WH calls). NarrowTile is not a parameter of `reconfig_packer_data_format` [S].
   - Neither: MOP and packer counters. A tile shape change needs a pack init as well.

**Possible LLK defect, hypothesis.** `reconfig_packer_data_format` on WH loads the low half of `TMP_LO` and writes it
with `REG2FLOP` SizeSel=2, commented "16-bit write". The ISA document and ttsim both perform a 32-bit write for
SizeSel=2, so the upper half of config word 2 would receive the old upper half of `TMP_LO`. The upper half was always
zero in this corpus, so no effect was observed. It was not tested on Wormhole silicon.

## 8. The existing sanitizer on the corpus [E-sim]

`results/C-sanitizer-corpus.json`. Every corpus program ran again with `TT_METAL_LLK_SANITIZER=1` and device print as the
carrier.

| Result                                          | WH TTNN | WH LLK | BH TTNN | BH LLK |
| ----------------------------------------------- | ------- | ------ | ------- | ------ |
| Does not build: a hook is marked unsupported    | 110     | 91     | 119     | 168    |
| Runs, no report                                 | 48      | 99     | 42      | 118    |
| Runs, with reports                              | 3       | 3      | 2       | 3      |
| Stops on a missing simulator feature, as before | 2       | 1      | 0       | 1      |
| Test skips the architecture                     | 0       | 151    | 0       | 55     |

- **The sanitizer cannot be built for 56% of the WH programs (201 of 357) and 63% of the BH programs (287 of 453)** that are
  not skipped. One unsupported hook stops the link of its TRISC, so nothing in the program is checked. In 157 of the 201 WH
  programs and 164 of the 287 BH programs the only unsupported functions are SFPU inits. The shares describe this corpus,
  which has many SFPU operations, not real workloads.
- **All 11 reporting programs are monitor mismatches, not kernel defects.** There are two causes.
  - *Transpose, 9 programs* (5 WH, 4 BH). `transpose_init` calls `llk_unpack_A_init` with acc_to_dest true and
    `transpose_tile` calls `llk_unpack_A` with acc_to_dest false. The hook demands equality
    (`OperationUnpackUnary::AccumulateToDest`). A comment at `_llk_unpack_A_asserts_check_unpacker_B_` in `llk_unpack_A.h`
    describes this pair as intended, because the MOP set up by the init unpacks only SrcA [S]. A contract needs the
    relation "init true, execute false is allowed for transpose", not equality.
  - *Conditional geometry reconfigure, 2 programs* (`TensixReconfigFormatAndGeometry`, both architectures).
    `reconfig_data_format_srca(old, new)` changes the face count from 4 to 2 and the x dimension from 256 to 128 in the
    trace. The hook discards both, so the record keeps 4 and the next `copy_tile` is reported. This is the effect predicted
    in section 7, question 2.
- The gtests among them (6 programs) check their outputs and pass. The 5 TTNN programs were not checked for values.
- **The unsupported set and the false reports are both specification gaps**, not limits of runtime monitoring.

The unsupported functions of a program are found by expanding every instruction of its ordinary ELF and matching source
file and function line with the hook inventory of Track A. This names every unsupported function that was compiled in, which
can be more than the ones that broke the link.

## 9. Cost of the existing sanitizer

**Hooks disabled: no cost.** One variant per (architecture, kernel source, role) was rebuilt twice with the logged JIT
commands: against the pinned headers, and against a copy in which all 564 uses of `SAN_HOOK`, `LLK_SAN_FUNCTION` and
`LLK_SAN_SILENT_ZONE` in 149 files were deleted. All loaded ELF sections are byte-identical in **612 of 612 contexts** (246 WH,
366 BH), and equal to the binary the JIT compiler had produced. The dependency files show that no header with `SAN_HOOK(` was
left in the second build. `results/C-hook-identity.jsonl` [E-host].

**Hooks enabled** (WH simulator and host). Modes: *off*; *print*, device print enabled with hooks off; *sanitizer*, device
print and hooks. Print is the right baseline for the hooks, because it already compiles tensor shape coverage messages into the
LLK code of UNPACK and MATH.

| Median                                        | Role   | Off  | Print | Sanitizer | Sanitizer over print |
| --------------------------------------------- | ------ | ---- | ----- | --------- | -------------------- |
| `.text` bytes, 50 kernel variants per role    | UNPACK | 1688 | 2944  | 10474     | 3.5 (2.1 to 7.0)     |
|                                               | MATH   | 1096 | 1726  | 7258      | 3.9 (3.2 to 7.1)     |
|                                               | PACK   | 2570 | 2570  | 8100      | 3.5 (2.5 to 5.1)     |
| Simulated kernel time relative to off         | UNPACK | 1    | 1.00  | 4.46      | not computed         |
|                                               | MATH   | 1    | 1.00  | 4.99      | not computed         |
|                                               | PACK   | 1    | 1.00  | 3.58      | not computed         |
| Compile and link, seconds, 4 kernels per role | UNPACK | 0.81 | 1.09  | 3.90      | 3.4 for all roles    |
|                                               | MATH   | 0.83 | 1.20  | 2.88      | (2.1 to 4.2)         |
|                                               | PACK   | 0.83 | 0.94  | 3.32      |                      |

- **Text and time**: the 51 WH TTNN programs that run to the end in all three modes. Variants are matched across modes by the
  content of their generated files, since the hash differs. `.data` and `.bss` together grow by 48 bytes at the median. The
  shadow state is a separate object of at most 1024 bytes in L1 (`MEM_LLK_DEBUG_BASE`, Track A) and is not counted. `results/C-sanitizer-overhead.json`.
- **Simulated time** is the ttsim clock from kernel entry to kernel exit, summed per thread. It includes waiting for the other
  threads, the programs process few tiles, and ttsim is not cycle accurate. It shows the order of magnitude only. **No time was
  measured on the card.** Three of the 51 programs print a report, which adds time.
- **Compile time**: 12 contexts, 5 repetitions, modes interleaved, one process at a time, 180 builds. Every rebuilt ELF has the
  section sizes of the JIT build. Compiler peak memory rises from 99 to 288 MiB. The machine load rose from 11 to 30 during the
  run, from jobs that are not mine. The median ratio of sanitizer to off stayed between 4.2 and 4.5 in all five repetitions, so the load
  did not change the result. `results/C-sanitizer-build-cost.jsonl`.
- **A long test can exceed its time limit with the hooks on.** Six reduce tests (two on WH, four on BH) take about 90 s without
  the sanitizer and did not finish in 400 s with it. They finish without a report when given 1200 s. The 539 to 592 s they needed
  are unfenced bookkeeping times under other load, so no ratio is derived from them.

## 10. Threats to validity

- The corpus has 1016 small programs chosen for operation coverage. Its shares do not estimate rates in real workloads.
- ttsim comes from the vendor and is not independent evidence of silicon behaviour. Only the defect in section 3 and the
  sanitizer's print mode on it were run on a card, and that card is a Blackhole.
- TTNN outputs were not compared with a reference, so "runs, no report" does not mean "correct".
- The analyzer supports Wormhole only. The BH contexts of the corpus have traces but no static findings.
- Two JSON files exceed the 1000 KB limit of the repository's commit hook (`prototypes/corpus/manifest.json` and
  `results/C-traced-footprints.json`).
