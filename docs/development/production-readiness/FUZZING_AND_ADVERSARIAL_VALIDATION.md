# Fuzzing and adversarial validation

Two campaigns look for wrong verdicts of `tt-contract-check`. The first checks the solver on generated IR against a reference interpreter. The second, described here, checks the whole tool on whole kernels.

## Kernel campaign

The sections up to "Pass criteria" were written and committed before the first run.

### Properties

Every answer is judged for one thread (unpack, math, pack) and one property of the report.

| Property           | A thread breaks it if, on some path that the kernel can take,                                                                                                                                                                                              |
| ------------------ | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `configuration`    | an operation runs while the unit is programmed for a different operation, or while the unpacker or packer is set to a data format that the circular buffer does not have, or while a mode that needs an `uninit` is still active                           |
| `windows`          | Dst is used outside acquire and commit (math) or wait and release (pack), a Dst index is 8 or more with half synchronization and 16-bit Dst, or a tile of a circular buffer is read, written, popped or pushed that the thread did not wait for or reserve |
| `shared-registers` | an SFPU constant, a replay slot or an SFPLOADMACRO register that an operation relies on was overwritten with another value since the `init` of the operation                                                                                               |
| `assertions`       | an assertion of the library fails. The oracle does not predict this property. A reported violation of it in a valid kernel is examined by hand                                                                                                             |

Not covered, and never counted as an error of the tool: missing pops or pushes (they block other threads), wrong numbers from a correctly programmed unit (a wrong operand with the right format, a transposition or accumulation mode that the kernel asked for), and the order of threads.

### Oracle

The oracle is a state machine in `tests/contract/fuzz/oracle.py`. It runs the generated kernel for every combination of runtime arguments out of 0, 1, 2 and 3 and records each broken rule. Its rules come from these sources, never from `specs/contracts/llk_contracts.yaml` and never from an answer of the tool:

- the compute API headers and the LLK sources of the pinned TT-Metal revision, for what each `init` programs and what each operation needs,
- the labelled kernels in `tests/contract/`,
- the code that SFPI GCC generates, for the shared registers. The compiler records SFPU loops in replay slots by itself, so the source alone does not show which slots an operation overwrites.

If the sources do not settle a case, the label is "unknown" and the answer is only recorded. A label for one thread does not depend on the others.

### Classes

| Label   | Verdict of the property           | Class                       |
| ------- | --------------------------------- | --------------------------- |
| broken  | `violation`, `possible-violation` | found                       |
| broken  | `conditional`, `undecided`        | not decided                 |
| broken  | `incomplete`                      | unsupported, and said so    |
| broken  | `satisfied`                       | **false negative**          |
| holds   | `satisfied`, `conditional`        | proved                      |
| holds   | `undecided`                       | not decided                 |
| holds   | `incomplete`                      | unsupported, and said so    |
| holds   | `possible-violation`              | false positive              |
| holds   | `violation`                       | **definite false positive** |
| any     | the tool fails, SFPI GCC accepts  | compile failure of the tool |
| any     | SFPI GCC rejects the kernel, too  | invalid input, not counted  |
| any     | no answer within 60 seconds       | timeout, never a success    |
| unknown | anything                          | recorded only               |

`conditional` counts as "not decided" for a broken property, because the reported condition does not say that the kernel is wrong. If the oracle finds that a rule is broken only in some of the visits of a call, `violated-on-all-states` at that call is a definite false positive, too.

A disagreement is confirmed if the label follows from a named line of the LLK sources, from the generated device code, or from a different result on ttsim. Otherwise it stays unexplained and is reported as such. One root cause counts once, however many kernels show it.

### Mutants

A mutant of a corpus kernel is

- confirmed invalid if a rule above is broken by an argument that is written down with the mutation rule,
- equivalent if the thread executes the same Tensix instructions, checked on the code of SFPI GCC, or if a named rule makes the change harmless,
- unknown otherwise. An unknown mutant that the tool calls `satisfied` is a survivor without explanation and is listed. It never counts as equivalent.

The mutation score of a rule is the number of found mutants divided by the number of confirmed invalid ones. The rules are tuned on the development split. The holdout split runs once, at the end.

### Seeds and budgets

| Campaign             | Seeds     | Size                                                             |
| -------------------- | --------- | ---------------------------------------------------------------- |
| CTest, label `fuzz`  | 1         | about one minute with 20 jobs, and all stored regression inputs  |
| Generated kernels    | 1 to 2000 | one valid and one invalid kernel for each seed and configuration |
| Mutants, development | 1         | up to 40 for each rule and architecture                          |
| Mutants, holdout     | 1         | up to 40 for each rule and architecture, once                    |
| Relations            | 1 to 200  | every relation on one valid and one invalid kernel for each seed |

A configuration is an architecture (Wormhole, Blackhole) with SFPLOADMACRO enabled or disabled. If a budget runs out, the report gives the number of kernels that ran.

### Pass criteria

1. No confirmed false negative and no confirmed definite false positive is open. Each one blocks the release.
2. Every other false positive has a root cause.
3. At least 99% of the generated kernels compile, and no kernel fails in the tool but compiles with SFPI GCC.
4. No timeout.
5. Every surviving mutant that is confirmed invalid has a root cause, and every unexplained survivor is listed.
6. The stored regression inputs give the expected answers.

### Amendments

The sections above are unchanged since their first commit. These points were changed after results of earlier engine revisions were seen.

- One rule for `assertions` is judged now: a reconfiguration of the packer while the mask of a reduction is active. All other assertions are still not predicted.
- New rules: a missing `compute_kernel_hw_startup`, SFPU address modes 6 and 7, SFPU data registers (LReg 0 to 7), replay slots that the compiler records for another function, the zero flag that `copy_init` sets, the packer layout that `pack_init` sets, and different numbers of commits and releases. These cases are "unknown": a startup in the wrong place, `pack_init` under a reduce mask, a tile that a binary SFPU operation computes from a whole and a reduced tile, different numbers of sections without a repeated acquire or wait, and what the packer reads if math and pack end different numbers of sections. In the last case the schedule decides which tiles are in Dst, so only the sections are judged, not the mask.
- Address modes are judged as `shared-registers`, because the tool reports them there.
- Two classes are new. "Found by another property": the tool calls the broken property `satisfied`, but reports a violation of another property somewhere in the same thread. This can hide a wrong `satisfied`, so its count is reported. "Found in another thread": a violation in a thread that keeps the rule, at a line where another thread breaks one.
- A known issue is counted by its number. In `regressions/cases.json`, `"open"` marks a defect, and `"limit"` marks a wrong answer that the tool keeps for now. Both still fail criterion 1.
- The evidence for mutants has more levels, see below. "The same Tensix instructions" was too weak, because no run may reach the changed statement, and the configuration may differ.
- CTest uses the seeds 1 to 8 for kernels and seed 1 for relations.
- A budget that runs out gives exit status 3. It gave 0 before.
- Mutants are interpreted with 15 sets of runtime arguments instead of seven. With seven, a deleted `pack_reconfig_data_format` in `softmax.cpp` counted as equivalent, and the right report of the tool as a false positive. The packer keeps the format of the reduction only if `Wt` is 0 in a loop with two rows, and no set had these values.

### Generator

`generate.py` builds a valid kernel from one to four phases. A phase uses Dst once or in a loop. It has one or two FPU operations (element-wise, broadcast, copy, transposition, matrix multiplication, reduction) and up to three SFPU operations, with their inits, reconfigurations and circular buffer calls. Counts and branches may depend on runtime arguments, and some inits are in a function that is not inlined. Every tenth phase packs a reduced and an ordinary tile from the same section. The oracle checks the result, and a kernel with a broken or unknown rule is drawn again.

A broken kernel is a valid one with one change: a call is deleted, moved, duplicated or put behind a condition, or an operand is replaced. The seed selects the rule. A change that breaks only this rule is preferred. If there is none, the kernel breaks other rules as well, or instead, and the record names the rules that the oracle found.

`sfpu_effects.json` says for each SFPU operation which constants, slots, macro registers and address modes its init writes and its execution needs. `sfpu_effects.py` derives it from the code of SFPI GCC, which `device_code.py` interprets.

### Mutation of real kernels

`mutate.py` changes one statement of a kernel from the TTNN corpus. SFPI GCC compiles the original and the mutant, and both are interpreted with 15 sets of runtime arguments: all 1, all 2, all 3, and twelve fixed random sets of the values 0, 1 and 2. The evidence for a thread is one of these:

| Evidence        | Meaning                                                                                                                                   |
| --------------- | ----------------------------------------------------------------------------------------------------------------------------------------- |
| same code       | the compiler produces the same program                                                                                                    |
| not reached     | another program, but no run comes to the changed statement                                                                                |
| same trace      | the same unpack, compute and pack instructions with the same configuration                                                                |
| configuration   | the same instructions with another configuration                                                                                          |
| instructions    | the unit executes other instructions                                                                                                      |
| not guarded     | a buffer is popped or pushed, but its counters are never checked                                                                          |
| not interpreted | the interpreter gives up, for example after 3,000,000 instructions, or a run of the original ends and the same run of the mutant does not |

`RULES` in `mutate.py` states for each of the 21 rules which evidence proves that a mutant is invalid, and which evidence in all threads proves that it is equivalent. A deleted `uninit` without an effect is "unknown", because the headers demand the call. A new finding on an equivalent mutant is a "false positive". "Violated before" means that the original was already violated and nothing new is found.

### Metamorphic relations

`relations.py` changes generated kernels without changing their meaning.

| Relation                                               | What must hold for the answers                                                   |
| ------------------------------------------------------ | -------------------------------------------------------------------------------- |
| rename variables                                       | the same verdicts and findings                                                   |
| insert empty statements and pure arithmetic            | the same verdicts and findings                                                   |
| move neighbouring calls into an always-inline function | the same verdicts and findings                                                   |
| exchange two independent neighbouring calls            | the same verdicts and findings                                                   |
| repeat an init or a reconfiguration                    | the same verdicts and findings                                                   |
| copy code to both sides of an opaque branch            | a verdict may become less certain, but not go from satisfied to violated or back |
| take the first iteration out of a loop                 | a verdict may become less certain, but not go from satisfied to violated or back |

### Formats of the sources and of copies

`source_formats.py` checks the rules for the formats of both sources (K37, K41 to K43, K46 to K50, K52, K54). A kernel reads tiles of one format, and something else is configured for another one: SrcA or SrcB in the math thread only, or the whole kernel for the source that the operation does not unpack to. In another scenario, the second tile of the operation has the other format. The program runs eight formats of tiles against 14 other formats with 18 operations, on both architectures and with both widths of the destination register, 17,882 kernels.

Its oracle is a model of the instructions that the library issues, written after the ISA pages `ELWADD`, `GMPOOL`, `MOVA2D`, `MOVB2D`, `MOVD2A`, `MOVD2B`, `MatrixUnit` and `SrcASrcB`. It sends datums of the format through them, and the kernel is right if each arrives as the same number. Three other sources check the model:

- **Simulator.** `simulate_formats.py` runs the kernels on both simulated chips and compares the packed tiles with those of a kernel without the foreign format. There is no contradiction in 2,159 kernels for each chip. In 531 kernels for Wormhole and 738 for Blackhole both tiles exist and agree with the oracle. The simulator refuses the others, or there is no reference to compare with ([evidence/source-formats-simulators.json](evidence/source-formats-simulators.json)).
- **Card.** The cases of `cases_of_sources` and `cases_of_arithmetic` in `run_card.py`, and the measurements in [evidence/fpu-arithmetic.json](evidence/fpu-arithmetic.json), for Blackhole only.
- **Emulation.** An interpreter for the compiled code of the 32-bit broadcasts, which the simulator refuses on Wormhole ([evidence/broadcast-32-bits-emulated.json](evidence/broadcast-32-bits-emulated.json)). It follows the documentation and is no measurement.

The first version had 2,548 kernels. It knew only SrcA of seven operations and repeated the reasoning of the rule instead of modelling the hardware. It gave no wrong answer for 5621a08, although review R5 found wrong verdicts there (E12). The second one had 12,362 kernels and was wrong in three points (E14). Left out are copies of 32-bit tiles and 8-bit integers with a 16-bit register. `regressions/cases.json` covers fast tilize and the flag for zeros.

`copy_formats.py` checks the init of a copy (K36). A kernel initializes a copy for one format and copies a tile of another one, with three variants of the init and with `transpose`, `tilize` and `untilize`, on both architectures and with both widths of the destination register, 4,056 kernels. Its oracle is the device code: SFPI GCC compiles the math thread, and the kernel is right if the copy issues the same instructions with the same configuration as after a second, matching init. One exception comes from the card and the ISA pages: on Blackhole, a floating-point datum with an exponent of eight bits may be moved into a 32-bit register. Another one comes from MatrixUnitArithmetic.md: a copy into a 32-bit register also works if the flag for the sign of zero is cleared, except for UInt16 (K53). The version of the tool before this program gave 1,076 wrong answers for the first 3,312 kernels, most of them false violations for Tf32, Int8 and UInt8. 32-bit formats are left out. 8-bit integers with a 16-bit register are always wrong (K52).

### Minimization

`minimize.py` deletes statements and removes blocks while the class of the failure stays, and it never breaks a rule that the given kernel keeps. Failures with the same cause are one issue. Their minimized kernels are in `tests/contract/fuzz/regressions/`.

### Final campaign

This plan was written before the final revision was tested. The final campaign runs once on a frozen binary, after all findings of the independent review are fixed. It uses seeds that no earlier run used, so that fixes cannot be tuned to it.

| Part                 | Input                                                                | Must hold                                       |
| -------------------- | -------------------------------------------------------------------- | ----------------------------------------------- |
| Generated kernels    | seeds 2001 to 4000 in four configurations, 16,000 kernels            | criteria 1 to 4 above                           |
| Relations            | seeds 201 to 300 in four configurations                              | every relation                                  |
| Mutants, development | seed 1, up to 40 for each rule and architecture                      | criterion 5                                     |
| Mutants, holdout     | seed 1, up to 40 for each rule and architecture, only once           | criterion 5                                     |
| Solver               | 100,000 seeds from 8,000,000                                         | no wrong answer without a known issue, no crash |
| Input readers        | 60 seconds for each of the three readers                             | no crash, leak or timeout                       |
| Native sanitizers    | unit tests, 300 solver seeds, every sixth context of the TTNN corpus | no report                                       |
| Regressions          | all stored kernels and all labelled kernels                          | criterion 6, no unexplained difference          |

If a part finds a new confirmed soundness defect, the defect is fixed, and all parts run again on the new revision with the next unused seeds. The holdout split cannot be repeated without tuning. Its first result stays in the report, whatever a second run gives.

The first run of the mutants on the final revision was invalid. An error in `mutate.py` cut the statements (E7 in [ISSUES.md](ISSUES.md)), and 1,033 of 1,196 holdout mutants did not compile. The other 163 gave no wrong answer. Both splits ran again with the corrected script and the same frozen tool. No part of the tool was changed in between, so the holdout split was not used for tuning.

### Second run

The first run found one soundness defect, K30, and errors in the oracle, E8. The defect is fixed, and all parts run again on the fixed revision. Criteria and budgets stay the same.

| Part                 | Input                                                                                            |
| -------------------- | ------------------------------------------------------------------------------------------------ |
| Generated kernels    | seeds 4001 to 6000 in four configurations, 16,000 kernels                                        |
| Relations            | seeds 301 to 400 in four configurations                                                          |
| Mutants, both splits | the same mutants, with the corrected proof rules. This checks the fix and is no independent test |
| Solver               | 100,000 seeds from 8,600,000                                                                     |
| Native sanitizers    | unit tests, 300 solver seeds from 8,400,000, every sixth context of the TTNN corpus              |
| Regressions          | all stored kernels and all labelled kernels                                                      |
| Formats              | `source_formats.py` and `copy_formats.py`, added after review R4 and extended after R5 and R6    |

The machine was lost during the preparation of this run. K5, K17, K32 and K33 were fixed before it started, and no seed of this table was used while they were fixed. Reviews R2 to R4 then led to K35 to K40, again without these seeds. A run on 0815dc7 was stopped after a few batches because of R3, and its results were deleted unread. A run on 5621a08 was stopped because of R5. Of its results, only those of the solver had been read: 100,000 seeds from 8,300,000 with one wrong answer, seed 8373369. LLVM moved a debug location there, a known limit of the tool. One more function, seed 8377427, was not supported. The solver therefore gets new seeds, although neither the solver nor its fuzzer changed. The other results were deleted unread, so the seeds of the kernels and relations are still unused. Reviews R6 and R7 led to K46 to K56 before a run on 85bc4a3 was started, also without these seeds. A run on bc65b93 was stopped because of R8 (K57). Its finished parts were read: the regressions, 21,938 kernels with source formats and copies, and 100,000 solver seeds from 8,500,000, all without a wrong answer. The solver gets new seeds again. The mutants had not finished, and the relations and kernels had not started. The reader of contract files changed with K5, so the input readers run again, too, with 60 seconds each. `campaign.py` runs the parts in batches, except the input readers and the sanitizers, which need other builds.

Reviews R9 and R10 led to K58 to K61. The run on 2c3f8d5 then used all seeds of this table for the first time, and all 57 batches finished. It found no new defect of the tool and one error of the oracle (E16). The first pass criterion is not met, because K17 is open. [VALIDATION_REPORT.md](VALIDATION_REPORT.md) has the results.

## Runs on the card

`tests/contract/run_card.py` runs a fixed list of reviewed kernels on a Blackhole card and compares the tiles of each variant with those of a kernel that initializes everything. It never runs a generated kernel. Each case has a process of its own and a time limit, and after a timeout nothing else runs. A reference tile of zeros is an error.

[evidence/card-suite-blackhole.json](evidence/card-suite-blackhole.json) holds the last run with 61 cases and 128 kernels, five launches each. All 39 kernels with a defect give wrong tiles. Nine of them are: stale edge masks (three kernels), a lost value in `LReg[4]` to `LReg[7]`, overwritten replay slots, a foreign address mode, a missing `tilize` cleanup, a lost sign of zero, and the packer layout of another format. The tenth is the defect of `unary_bcast` that the tool missed before K5. It gives 288 wrong elements for UInt16. Two come from review R2: a reduction over an older tile that is packed without the edge masks (960 wrong elements), and a UInt16 copy after an init for the integer FPU (416). Four come from review R3: a sum of such reductions (960), `reduce_block_max_row` over an older tile (495), an untilizing pack of one (512), and a UInt16 copy after `copy_init<false>` with a 32-bit destination register, followed by a typecast (992). Five come from review R4 and the work on it: an Int8 copy after `copy_init<false>` (1,012), two copies after `copy_init<true>` in a 16-bit build (UInt16 with 448 wrong elements, and -0.0, which loses its sign), and a broadcast and a reduction of bfloat16 tiles while the math unit is set to integers (all 1,024 elements, and all 32 elements of the result). Twelve come from review R5 and the work on it: copies, a transposition, broadcasts and operations that reuse Dst with a wrong flag for integers, a wrong format on the other source, or tiles whose exponent of five bits or 8-bit integers a 32-bit destination register cannot give back (1,024 wrong elements each). Five come from the work on review R6: a sum of a bfloat16 tile with one of uint8 or fp8_e4m3 (1,024 wrong elements each), a fast tilize of uint16 and one of uint8 (1,024 and 544, 512 and 512, in two tiles), and a copy of fp8_e4m3 with the flag that keeps the sign of zero (79, all its zeros). Without the typecast, the UInt16 copy is right on Blackhole, and so are copies of bfloat16, bfloat8_b and float32. The unpacker writes int32 straight to the destination register, and for uint8 both inits select the same instruction, so these two cases only show that the kernel works. The kernels that the tool accepts since K5 and K17 give the same tiles as with a second init.

`two_sections_one_release` is left out. When the kernels of `two_sections` were launched repeatedly, the card hung until it was reset with `tt-smi -r`. Which launch hung was not determined. A likely cause is that the packer never releases the second section, and the initialization of the next kernel waits for that.

This is evidence for Blackhole only. There is no Wormhole card, and the runtime of the card is three days older than the submodule.

## Solver campaign

`ttkl_contract_fuzz` generates LLVM functions with the markers that hooks leave behind, runs the solver on them, and compares each answer with a reference interpreter. It needs no TT-Metal and no device.

The interpreter shares no code with the solver. It executes one path at a time with concrete values and has no joins, no widening and no symbolic values. `reference_semantics.cpp` states the rules, and `reference_registers.cpp` states what instructions do to shared registers. If a function has few unknown inputs, all of them are enumerated. Otherwise random runs are used, so a missed violation is certain, but its absence is not a proof.

| Answer of the tool                   | Wrong if                                            |
| ------------------------------------ | --------------------------------------------------- |
| satisfied                            | one run breaks the requirement                      |
| violated in every state              | one run reaches the place and keeps the requirement |
| violated in the last iteration       | a run shows that it is not the last iteration       |
| possible violation, undecided, a gap | never. These answers are counted as "open"          |

The generator covers nested and irregular loops, `phi` cycles, tables indexed with merged or chosen numbers, switches, calls that are not inlined, partition limits from 1 up, silent zones, all four windows, operation scopes with replay and macro-operations, and raw configuration writes. `soundness_reducer.cpp` shrinks a failing function. Each confirmed defect has a test in `soundness_test.cpp`.

### Input fuzzing

`ttkl_input_fuzz` is a libFuzzer target for the three readers of untrusted text and bits. The first byte selects the reader: capture logs with the command translation, contract files, or instruction words. It is built only if the compiler flags enable coverage:

```bash
cmake -S . -B build-fuzz -G Ninja -DBUILD_KERNELS=OFF -DTTKL_BUILD_TESTS=ON \
  -DCMAKE_CXX_FLAGS="-fsanitize=fuzzer-no-link,address,undefined -fno-sanitize=vptr"
cmake --build build-fuzz --target ttkl_input_fuzz
```

Clang itself parses the kernels, and it is not a target.

### Native sanitizers

```bash
cmake -S . -B build-asan -G Ninja -DBUILD_KERNELS=OFF -DTTKL_BUILD_TESTS=ON \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-sanitize=vptr -fno-omit-frame-pointer"
cmake --build build-asan
export ASAN_OPTIONS=detect_leaks=1:allow_user_poisoning=0:fast_unwind_on_malloc=0
export LSAN_OPTIONS=suppressions=$PWD/tests/lsan.supp
```

The build has no `NDEBUG`, so the assertions of LLVM headers are on. It runs the unit tests, solver seeds and real contexts.

`allow_user_poisoning=0` is necessary, because the installed LLVM library is built without AddressSanitizer (E6 in [ISSUES.md](ISSUES.md)). It turns off only the marks that a program sets itself. This project sets none. Checks of the heap, the stack, globals, freed memory and leaks stay on. The suppression names one function of Clang 20 that leaks the text of a diagnostic. It matches only with complete stacks, which `fast_unwind_on_malloc=0` gives. A solver seed may take 30 times longer than in a release build, so give `ttkl_contract_fuzz` the option `--seconds-per-seed=300`.
