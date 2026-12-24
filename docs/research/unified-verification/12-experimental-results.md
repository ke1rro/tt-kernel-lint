# 12. Experimental results

Question: **what did the prototype find, what did it miss, and what does it cost?** Methods and definitions are in [13](13-validation-and-benchmarking.md). Raw data is in `results/`.

**Setup.** TT-Metal `07fac6de536`, SFPI 7.90.0, ttsim `3006b5c`, tt-kernel-lint `4316f5f`, LLVM 20, a server with 96 hardware threads, one Blackhole p150b. "Card" always means this Blackhole. No Wormhole silicon was available.

## 12.1 Detection on labelled kernels

The unit is one thread of one kernel. *Undecided on a wrong thread counts as missed.*

**Lifecycle**: 33 kernels, 99 threads, 24 wrong [E-host, E-sim].

| Tool                      | Found | Missed | False alarms | Precision | Recall | F1   |
| ------------------------- | ----- | ------ | ------------ | --------- | ------ | ---- |
| Static backend, WH and BH | 24    | 0      | 2            | 0.92      | 1.00   | 0.96 |
| Monitor, WH and BH        | 22    | 2      | 2            | 0.92      | 0.92   | 0.92 |
| LLK Sanitizer, WH         | 15    | 9      | 2            | 0.88      | 0.63   | 0.73 |
| LLK Sanitizer, BH         | 13    | 11     | 2            | 0.87      | 0.54   | 0.67 |
| Current linter, WH        | 14    | 10     | 19           | 0.42      | 0.58   | 0.49 |

**Windows**: 24 kernels, 72 threads, 15 wrong [E-host, E-sim]. Missing or wrong waits, reserves, pops and pushes, DST sections and indices.

| Tool                      | Found | Missed | False alarms | Precision | Recall | F1   |
| ------------------------- | ----- | ------ | ------------ | --------- | ------ | ---- |
| Static backend, WH and BH | 15    | 0      | 0            | 1.00      | 1.00   | 1.00 |
| Monitor, WH and BH        | 15    | 0      | 0            | 1.00      | 1.00   | 1.00 |
| LLK Sanitizer, WH and BH  | 0     | 15     | 0            |           | 0.00   |      |
| Current linter, WH        | 4     | 11     | 2            | 0.67      | 0.27   | 0.38 |

Every difference explained:

| Case                                   | Who                        | Cause                                                                                                                                   |
| -------------------------------------- | -------------------------- | --------------------------------------------------------------------------------------------------------------------------------------- |
| `callbackmath`, `callbackunpack`, MATH | both backends, sanitizer   | the MATH part of `reduce_uninit` is missing. Its body is empty, so the hardware is fine. **Class: API policy**, inherited with the hook |
| `omit`, `dialect`, UNPACK              | monitor and sanitizer miss | the simulator aborts on MATH's first bad instruction, before UNPACK reaches its check. The static verdict means "wrong if reached"      |
| `ema_clear_previous_output`, MATH      | undecided on both sides    | the hook is marked `unsupported()`                                                                                                      |
| remaining misses of the sanitizer      | sanitizer                  | no window checks, no geometry of broadcast on UNPACK, `ema_tile` without hook                                                           |
| misses and alarms of the linter        | linter                     | destructors, direct LLK inits, correlated branches, loops ([00](00-prior-research-synthesis.md))                                        |

**These sets were written together with the rules.** High scores show that the rules express the intended properties. They do not estimate the detection rate on unknown kernels.

## 12.2 SFPU registers against device output

Each kernel combines operations that share constants or replay slots. In the variant `once` every operation is initialized once, and in `each` before every use. **The truth is the output**: a run is wrong if its tiles differ from the variant `each` or if it aborts.

| Target       | Runs | Wrong | Static right | Monitor right | Monitor false alarms |
| ------------ | ---- | ----- | ------------ | ------------- | -------------------- |
| WH simulator | 24   | 5     | **24**       | 22            | 2                    |
| BH simulator | 24   | 3     | **24**       | 22            | 2                    |
| Card         | 21   | 4     | **21**       | 21            | 0                    |

- **69 of 69 static verdicts agree with the output.** This is the strongest evidence for the register contracts, because the oracle knows nothing about them.
- The wrong runs differ between the architectures. `add, rand, exp` is wrong on WH only, and `add, relu_max, exp` on BH only.
- `add, cumsum, exp (fast)` is right on both simulators and **wrong on the card**. The static backend reports it for the silicon configuration.
- `add, exp, exp (fast init)` was added after the review (U10). Both simulators and the card compute wrong values, and all tools of this study now report it.
- The monitor's four false alarms come from contracts that cover all template instances of a function.
- Runs with a possible hang were not executed on the card, so it has fewer cases.

## 12.3 The PACK reconfiguration defect

An upstream test kernel reconfigures the packer for a second buffer and does not restore the first format. With one tile it passes. From the second block on its output is wrong in **32 of 32 configurations on both simulators and on the card**. One added line repairs all of them [E-sim, E-bh].

The static backend, the monitor and the sanitizer find it. The current linter does not. In block 3 the number of wrong elements changed between runs, so comparing outputs is a weaker oracle than comparing configuration.

## 12.4 Production kernels

TTNN contexts after all fixes \[E-host\]:

| Verdict of the context             | WH, 489 | BH, 483 |
| ---------------------------------- | ------- | ------- |
| every check proved                 | 115     | 98      |
| no violation, some check undecided | 348     | 356     |
| violated on some states            | 15      | 19      |
| violated on all states             | 11      | 10      |

If library assertions are left out, 426 and 393 contexts are fully proved. **Assertions cause most open checks**, because they compare configuration registers that are read back from the device.

LLK unit tests: WH 1638 contexts, 366 proved, 1180 undecided, 92 with violations. BH 3156 contexts, 541 proved, 2187 undecided, 407 with violations, 21 not analyzed because Clang rejects the kernel.

**What the reported violations are.** The truth is unknown here, so no precision is given. A context can appear in several rows.

| Finding                                                                | Contexts (WH) | Assessment                                                                                             |
| ---------------------------------------------------------------------- | ------------- | ------------------------------------------------------------------------------------------------------ |
| `layernorm`: pops more tiles than it waited for                        | 4             | the monitor reports the same at run time. Harmless if the tiles were already there. Protocol violation |
| `sort`: packs into a buffer without reserve                            | 1             | the same at run time. In-place use of a buffer                                                         |
| `bilinear`, `groupnorm`: use or pop without wait, pack without reserve | 3             | protocol violation, safe only if the producer is known to be ahead. The `groupnorm` variant never ran  |
| `bilinear`, `compute_pool_2d`: missing untilize teardown at the end    | 3             | API policy, the next kernel configures again                                                           |
| `groupnorm`: configuration with invalid formats                        | 2             | the variant is compiled with no valid buffer format and **was not executed**. "Wrong if reached"       |
| `conv_bmm_tilize`, `sdpa`, `moreh_dot`: some states                    | 5             | not resolved. At least one path needs a correlation that the analysis loses                            |
| assertions on some states                                              | 13            | see 12.5                                                                                               |

No finding in TTNN is confirmed as a wrong result. **None is claimed to be a bug.**

## 12.5 Library assertions as an independent check

The library has its own assertions. They read configuration registers back and share nothing with the contracts except the text that the static side also lowers. All TTNN programs ran with `LLK_ASSERT` enabled [E-sim].

| All TTNN programs with assertions enabled                   | WH    | BH    |
| ----------------------------------------------------------- | ----- | ----- |
| programs that finished, of 163                              | 140   | 163   |
| programs stopped by an assertion                            | **0** | **0** |
| static claims "violated on all states" in contexts that ran | 0     | 0     |
| the same in contexts that were compiled and never ran       | 2     | 1     |
| sites "violated on some states" in contexts that ran        | 41    | 45    |

The definite claims are consistent with the runs. **None of the 86 possible violations was confirmed.** They come from branch combinations that the analysis cannot exclude, or that these inputs do not reach. For assertions, "violated on some states" is therefore a weak signal and should not be shown as a warning by default [R].

## 12.6 Solver against monitor on real programs

Every TTNN program ran again under the monitor [E-sim]. 133 of 163 programs finished on WH and 161 on BH. 23 of the WH programs also fail without the monitor, because ttsim lacks an instruction. The other 7 and 2 are too large with the monitor.

| Contexts that ran and finished                       | WH  | BH  |
| ---------------------------------------------------- | --- | --- |
| compared                                             | 411 | 501 |
| slots that the monitor reports                       | 13  | 13  |
| of these missed or left undecided by the static side | 0   | 0   |
| static claims "violated on all states"               | 13  | 13  |
| of these not seen by the monitor                     | 0   | 0   |
| checks that the monitor itself could not decide      | 136 | 702 |

This comparison is weak evidence. Few slots were reported at all, the join works on slots and not on sites, and both sides share the contracts.

## 12.7 Comparison with the upstream sanitizer

Hooks as published, 11 programs in which the sanitizer reports something \[E-sim\]: the static backend reports the same 19 fields in the same programs. It also finds the PACK defect in two more programs for each chip. All 11 programs are correct. With the four repaired hooks, the 11 false reports disappear on both sides, and the PACK defect remains.

Host parity with the original policy: 384,000 random steps, 143,035 reports on both sides, **0 disagreements** [E-host].

## 12.8 Review and counterexamples

An independent agent tried to construct wrong kernels that the static side accepts. All twelve defects are fixed. The scripts are in `results/R-checks/`.

| #   | Defect                                                               | Layer      | Monitor also silent |
| --- | -------------------------------------------------------------------- | ---------- | ------------------- |
| U1  | a fact about the result of an unknown call survived the next call    | solver     | no                  |
| U2  | a stored condition was evaluated with values of the next iteration   | solver     | no                  |
| U3  | a count was truncated to the type of the other operand               | solver     | no                  |
| U4  | 64-bit switch values were truncated to 32 bits                       | solver     | no                  |
| U5  | an instruction word that cannot be decoded erased the declared use   | refinement | no                  |
| U6  | accesses in a callee that was not inlined were ignored               | refinement | no                  |
| U7  | a load on one path counted as a load on all paths                    | refinement | yes                 |
| U8  | recording part of a replay cell counted as the whole cell            | refinement | yes                 |
| U9  | constants read by recorded instructions were charged to the recorder | refinement | yes                 |
| U10 | an init with other template arguments counted as the right owner     | contract   | **yes**             |
| U11 | block operations checked only their first tile                       | contract   | **yes**             |
| U12 | most `LLK_ASSERT`s on UNPACK and MATH were replaced by nothing       | lowering   | not applicable      |

**Consequences for the results.** The fixes changed no verdict of the lifecycle and window sets and none of the 63 register runs that existed then. They removed three false alarms on BH and added findings in `bilinear` and `conv`. They more than doubled the number of open assertion checks, since most assertions had not been checked at all.

The monitor had defects too: an unchecked window index, a missing test for nested contracts, 16-bit owners. They are fixed. One documented precondition remains, counts below 65,536.

Random tests after the fixes \[E-host\]:

| Test                                                      | Size            | Wrong |
| --------------------------------------------------------- | --------------- | ----- |
| Static domain against monitor, exact values               | 476,542 decided | 0     |
| Static domain against monitor, random loss of information | 382,357 decided | 0     |
| Solver against monitor on generated kernels               | 26,000 kernels  | 0     |

The last row did not find U1 to U4 when they existed. **It must not be used as an argument for soundness.**

## 12.9 Ablation

WH TTNN, 489 contexts, contexts by verdict \[E-host\]:

| Configuration                         | Proved  | Undecided | Some states | All states |
| ------------------------------------- | ------- | --------- | ----------- | ---------- |
| All states joined at each block       | 46      | 433       | 0           | 10         |
| Limit 1                               | 46      | 423       | 9           | 11         |
| Limit 4                               | 115     | 351       | 12          | 11         |
| Limit 16                              | 115     | 349       | 14          | 11         |
| **Limit 64 (default)**                | **115** | **348**   | **15**      | **11**     |
| Limit 256                             | 115     | 348       | 15          | 11         |
| Unreported writes are unknown effects | 5       | 460       | 15          | 9          |

- **Path sensitivity pays**: 115 instead of 46 proved contexts. Four partitions are enough for nearly all of it.
- One context (`sdpa`, UNPACK) reaches the limit of 64.
- The last row is the sound treatment of writes without a hook. **It shows how much of the result rests on the assumption that these writes do not matter.**

## 12.10 Cost

### Static

One process at a time on an otherwise idle machine, 24 Wormhole TTNN contexts, fenced clock [E-host].

| Tool           | Median time | Maximum | Median peak memory | Maximum |
| -------------- | ----------- | ------- | ------------------ | ------- |
| Current linter | 0.80 s      | 1.25 s  | 114 MiB            | 125 MiB |
| Static backend | 1.10 s      | 2.10 s  | 139 MiB            | 147 MiB |

The static backend needs 1.33 times the time of the linter (median of the ratios). Nearly all of it is the Clang frontend, which parses the expanded contract headers. **The solver needs a median of 0.9 ms** on the 489 contexts and at most 0.7 s, in `sdpa`.

### Runtime

Median over 50 Wormhole programs in four builds, simulator [E-sim]. Kernels with SFPU operations are missing, because the sanitizer cannot build them.

| Per thread                      | UNPACK     | MATH      | PACK       |
| ------------------------------- | ---------- | --------- | ---------- |
| `.text`, off                    | 1,688      | 1,096     | 2,568      |
| `.text`, sanitizer              | 10,472     | 7,216     | 8,028      |
| `.text`, monitor                | **19,428** | **8,068** | **10,008** |
| time relative to off, sanitizer | 4.45       | 5.01      | 3.56       |
| time relative to off, monitor   | **5.37**   | **5.40**  | **4.30**   |

Time is the simulated clock between kernel entry and exit and includes waiting. Compile and link time grows by 2.6 with the monitor (median of 12 kernels, 1.9 to 4.0) and by 4.4 with the sanitizer [E-host].

**Disabled: no cost.** All loaded sections of 612 of 612 contexts are byte-identical to a build without contracts, on both architectures [E-host].

## 12.11 Extensibility

| Change that was made                                | Files | Lines (about)   | Solver changed | Monitor changed  |
| --------------------------------------------------- | ----- | --------------- | -------------- | ---------------- |
| Window family: circular buffers and DST             | 6     | 50 in the rules | operators only | operators, slots |
| Contracts for 176 SFPU functions                    | 0     | generated maps  | no             | no               |
| Window hooks for block operations, after the review | 1     | 130             | no             | no               |
| Owner per template instance, after the review       | 4     | 60              | no             | owner width      |
| Blackhole                                           | 2     | 50 and one map  | no             | no               |

A new operation needs no engine change. A new *property* needs one rule, one hook and one slot in each backend.

## 12.12 Negative results

1. The monitor is larger and slower than the sanitizer.
2. Most production contexts keep an open check.
3. Agreement of the backends, random kernels and the production corpus found none of the twelve defects.
4. Simulator tests cannot validate contracts for code that simulator builds leave out.
5. Internal consistency checks of a specification found none of the known wrong YAML entries.
6. Treating every unreported write as unknown makes the analysis nearly useless today.
