# Progress

Newest entry first. Times are UTC. Numbers come from the TTNN corpora with 489 Wormhole and 483 Blackhole contexts, unless stated otherwise.

## 2026-12-28: one engine and diagnostics with severities

- **Question.** Is the AST checker still needed, and can a violation with an uncertain consequence be a warning?
- **Finding.** No defect was found only by the old checker. The report kept one failed requirement for each place, so a warning could have hidden an error.
- **Change.** `tt-kernel-lint` is the only program. Findings have a severity and a category, and the policy decides about the exit status.
- **Evidence.** All 5,766 contexts of the corpora have the same verdicts and findings as in the final campaign.
- **Capture.** The configuration file and the live capture are taken from `feat/ttkl-cli`. JSON has an object with the verdict `not-analyzed` for each thread that fails.
- **Review.** The diagnostics were reviewed once, see [DIAGNOSTICS.md](DIAGNOSTICS.md). The removal of the old checker was not.
- **Open.** No new campaign, because no verdict changed.

## 2026-12-28, final campaign

- **Question.** Does the tool at 2c3f8d5 give a wrong answer for inputs that no fix was made for?
- **Result.** No new defect of the tool in 16,000 generated kernels, 3,026 mutants, 16,800 relations and 100,000 functions. One known limit gave a missed violation in the solver test, K31 explains two surviving mutants, and K17 gave one definite violation for a right kernel.
- **Finding.** The oracle was wrong for a tile that combines a reduced and a whole tile (E16). It is corrected, and three labels of 16,000 kernels change.
- **Open.** The first pass criterion is not met because of K17. The report says so.

## 2026-12-27, ninth review of the new rules

- **Question.** Did K57 to K60 break right kernels, and is there still a way around them?
- **Finding.** No right kernel without raw writes or wrong template arguments lost its verdict. Fast tilize hid a wrong width of the destination register, and functions one level below the hooked ones still started the FPU without a gap. One end of fast tilize was a wrong violation on Wormhole.
- **Change.** K61, and more functions in K59. The rule for Wormhole now follows the two banks of the configuration that fast tilize uses.
- **Evidence.** The simulator, for the changed width on both chips. Nothing ran on the card.

## 2026-12-27, seventh and eighth review of the new rules

- **Question.** Do the rules for formats hold for every way to start the FPU?
- **Finding.** No. The seventh review found reductions that were satisfied after a reconfiguration to a format that the FPU cannot compute with. The eighth review found that the fix ignored the flag for integers. It then listed every operation of the math thread, and found functions without any contract and a raw write to the width of the destination register that were satisfied. It also found a definite violation for a right kernel: `matmul_block_init` followed by a product of single tiles.
- **Cause.** The rules were attached to single functions of the API. Each review found another way around them. One field without a list of registers also hid every raw write to the registers of the startup.
- **Method.** All functions of both LLKs that issue arithmetic instructions of the FPU were listed. Exactly five operations have a contract, and each of them has rules for its formats. The functions below them now report a gap unless their caller has a contract.
- **Change.** K57 to K60. The engine got one new option, `delegates`, for functions that only call another operation.
- **Evidence.** The findings about the flag and the width were confirmed with the simulator for both chips, not on the card. In the corpora, no context became satisfied or a violation, and none stopped being one. Eight contexts of the LLK tests changed from incomplete to undecided.
- **Campaign.** The run on bc65b93 was stopped after the seventh review. Its finished parts had no wrong answer: 100,000 functions of the solver fuzzer, and 21,938 kernels with source formats and copies.
- **Tests.** 53 regression entries are new.

## 2026-12-27, fifth and sixth review of the new rules

- **Question.** Are the rules for formats right at 85bc4a3, and do they cover what the FPU cannot do at all?
- **Finding.** No. Kernels were satisfied that compute with UInt16, Int32, UInt32 or Float32 tiles, reduce tiles with exponents of five bits into a 32-bit register, use fast tilize for integers, or broadcast 32-bit tiles on Wormhole beside another format. A copy into a 32-bit register after a harmless reconfiguration was a definite violation. The sixth review looked at the fixes. It found no wrong violation, but reductions outside `reduce_tile` were still satisfied.
- **Cause.** The rules asked whether the configuration fits the tile, and not whether any configuration does. The oracle shared this view (E14).
- **Method.** Each finding was measured on the Blackhole card before the rule changed, except for the ones that concern only Wormhole. The card also disproved one sentence of ELWADD.md, so an existing rule was wrong (K54). `simulate_formats.py` now compares the oracle with both simulated chips. Its first runs used the wrong tree of the library: TT-Metal ignores `TT_METAL_HOME`, so the LLK was three days older than the submodule. The recorded runs use the LLK of the submodule.
- **Change.** K46 to K56, E14 and E15.
- **Result on TTNN.** The new rules report `transpose`, `permute`, `untilize` and `clone` of uint8 tensors and `max` of uint32 tensors. On the card, the first four give zeros and the last one gives wrong numbers (`evidence/ttnn-integers-blackhole.json`). These are defects of TTNN and not of the tool. The kernels of the corpora do not contain these variants.
- **Evidence.** All 4,056 answers of `copy_formats.py` are right, and all 17,882 of `source_formats.py` at 3bc0a7c, before K55. The oracle agrees with both simulated chips. The card suite has eight new cases with 16 kernels, and all 61 cases gave the expected tiles in five launches. No verdict changed in the 5,766 contexts of the corpora.
- **Tests.** 83 regression entries are new. 51 defects planted into the rules for formats and copies are all found. Six of them needed new cases.
- **Not confirmed.** K46, K47 and K56 rest on the documentation and the compiled code. The simulator refuses these broadcasts, and there is no Wormhole card.

## 2026-12-27, fourth review of the new rules

- **Question.** Are the rules for formats and copies right at 5621a08, and do the two programs that check them prove it?
- **Finding.** No. Kernels with a wrong flag for integers, with a wrong format on the source that an operation does not unpack to, and with a moved exponent of five bits were satisfied. A copy after a harmless change of one thread was a definite violation. Both programs had confirmed all of this.
- **Cause.** The oracle of `source_formats.py` came from the same reasoning as the rule. It knew SrcA and seven operations. What it left out, the rule left out, too. All cases need an integer buffer, an exponent of five bits beside one of eight bits, or a direct call of an LLK function, so no kernel of the corpora shows them.
- **Method.** The oracle is now a model of the instructions after the ISA pages, with 13 operations and both sources. It does not know the rule. It found two errors in the first version of the new rules, both wrong violations for Float16 tiles beside a block format.
- **Change.** K41 to K45 and E12. Reading the ISA pages for the model showed one more gap: operations that reuse Dst cannot read an exponent of five bits or an 8-bit integer from a 32-bit register.
- **Evidence.** For the tool at 5621a08, the new oracle finds 881 wrong answers in every fourth of its kernels: 704 are wrongly satisfied, 122 wrongly violated, and 55 should be undecided. All 12,362 answers of `source_formats.py` and all 3,900 of `copy_formats.py` are right now. The card suite has 18 new cases with 36 kernels, and all 53 cases gave the expected tiles in five launches. All 12 kernels with one of the new defects give 1,024 wrong elements of 1,024. Of the 5,766 contexts of the corpora, one has another verdict: `compute_kernel_sentinel` of the LLK tests was violated because of the exact comparison (K44) and is satisfied now. It only calls inits. Five more have the same verdict with other findings.
- **Tests.** 21 defects planted in the new rules are all found. Six of them needed new cases.
- **Diagnostics.** The lines that the tool reports in headers were too high by the number of lines that it had inserted above them. They are right now, checked for 4,109 functions in 142 headers (E13).
- **Not confirmed.** The rules for Wormhole come from the documentation alone. A row broadcast into its 32-bit register is undefined there, so the tool says undecided.

## 2026-12-27, third review of the new rules

- **Question.** Are the corrected fixes for K35 to K37 right?
- **Finding.** For the kernels of both earlier reviews, yes. Two verdicts were new and wrong: an Int8 copy after `copy_init<false>` on Blackhole was satisfied, and kernels that change the width of the destination register at run time were violated. The class of formats for Wormhole was too coarse, and four older gaps came up.
- **Cause.** The card had confirmed that a move and an addition of zero agree, but only for formats that really use both. The unpacker writes int32 straight to the destination register, and for uint8 both inits select the same instruction, so these cases compared nothing. The rule had been extended to all formats except UInt16.
- **Method.** Each review had found another error in the rule for source formats. `source_formats.py` now checks it for all pairs of formats against the ISA pages. Its first run found one more gap: the flag for integers was not checked for broadcasts, reductions and operations that reuse Dst. `copy_formats.py` does the same for copies, with the device code as its oracle. It found that a 16-bit build accepted every init for floating-point formats, and that the remaining false violations of K5 for Tf32, Int8 and UInt8 were unnecessary.
- **Change.** K35 to K37 corrected, K39 and K40 new. Two gaps stay and are listed in KNOWN_LIMITATIONS.md: `acc_to_dest` over older datums, and the format of SrcB in the math thread.
- **Evidence.** The new regression cases fail on e70fb21 and pass now. A first version of the check for `reduce_tile` reported three working `layernorm` kernels, because a sum over rows swaps its operands. The corpus comparison found it before the commit. Now none of the 5,766 contexts has another answer. The regressions find all 18 planted defects, four of them only after new cases. All 2,548 answers of `source_formats.py` and all 3,312 of `copy_formats.py` are right. The card confirms the Int8 copy (1,012 of 1,024 elements are wrong), the flag for integers (all elements of a broadcast and of a reduction), and the lost sign of -0.0 after `copy_init<true>` in a 16-bit build. It also shows that 8-bit integers do not work with a 16-bit destination register, whatever the kernel does. The tool does not report that, see KNOWN_LIMITATIONS.md.

## 2026-12-27, second review of the new rules

- **Question.** Are the fixes for K35 to K37 right?
- **Finding.** Not all of them. They reported definite violations for kernels that work, among them an unmodified kernel of tt-train, and they missed four variants of the same defects. The final campaign had started on this revision (0815dc7). It was stopped, and its few results were deleted unread.
- **Cause.** Each rule was derived from one defective kernel. What the hardware tolerates was not checked: which formats the FPU treats alike, which copies give the same datum on Blackhole, and that a reader may ignore datums outside a reduction.
- **Change.** K35 is undecided now instead of violated, K36 and K37 depend on the architecture. K38 is a defect of the tool that hid missing edge masks of untilizing packs.
- **Evidence.** The new regression kernels fail on 0815dc7 and pass now. Of 5,766 contexts, two of `sdpa` have one more undecided check, the known reload pattern. Ten defects planted in the new rules are all found. On the card, the four new defective kernels give 495 to 992 wrong elements of 1,024, and six formats are copied correctly after `copy_init<false>` if only the packer reads the tile. (For int32 and uint8, this compares nothing, see the third review.) All 28 cases of the card suite gave the expected tiles in five launches each.

## 2026-12-27, review of the new rules

- **Question.** Does an independent reviewer find a wrong verdict in the changes for K5, K17 and K32?
- **Finding.** Yes, three. K5 had removed the only check for two defects in the math thread, and K32 the only one for a reduced tile that is packed without the edge masks. In each case, the reason that I had given for the change was wrong or incomplete. The rule for constants (K17) holds on 8,556 pairs of operations.
- **Change.** K35, K36 and K37. K36 and K37 also cover two older cases.
- **Evidence.** The new regression kernels fail on the revision before. The answers for the 5,766 contexts of both corpora are unchanged, and 680 of their 1,922 kernels use a 32-bit destination register. The card confirms K35 and K36: 960 and 416 of 1,024 elements are wrong.
- **Tests.** The reviewer planted six defects that no test found. The tests find these and seven more now (E11).

## 2026-12-27, card and sanitizers

- **Question.** Do the defects that the tool reports change numbers on real hardware, and are the kernels right that it accepts since K5 and K17?
- **Result.** 18 cases with 42 kernels ran five times each on a Blackhole card. All twelve defective kernels give wrong tiles, and all accepted ones give the right tiles ([evidence/card-suite-blackhole.json](evidence/card-suite-blackhole.json)).
- **Mistakes on the way.** The first inputs hid two defects. Small integers read as floats are zero, so a wrong sum looked right. The UInt16 defect of `unary_bcast` shows only with bit patterns such as denormals, infinities or NaN.
- **A hang.** A kernel that releases one of two sections stopped the card, and it needed a reset.
- **Sanitizers.** The build with assertions found K34, a read past the operands of a call. It came with 5c8c0fc, after the last sanitizer run. The unit tests, 300 solver seeds and 162 real contexts pass now.

## 2026-12-27, known false violations

- **Question.** Which definite violations does the tool still report for kernels that the hardware executes correctly?
- **Baseline.** Revision 3b7b8e3 was built again after the loss of the machine, and all 14 test suites passed. On 1,600 generated kernels it gave 17 definite false violations: 16 are K5 and one is K32. Of 1,592 mutants, 13 were false positives: 11 are K5 and one is K17. The last one was an error of the oracle, which never ran the path that the tool reported.
- **Change.** K17: the solver follows the content of the programmable SFPU constants. K32: `reduce_uninit` has no effect in the math thread. K5: contracts state what an init takes from a data format, with evidence for 15 formats. K5 also uncovered a missed defect in `unary_bcast`, and K17 led to K33.
- **Evidence.** All 15 test suites pass. K17 and K32 change no answer in the TTNN and LLK corpora with 5,766 contexts. K5 changes four contexts of `welford_reduce_hw`, where one undecided check is gone. On a Blackhole card the three variants of K32 give the same tile ([evidence/reduce-uninit-order.json](evidence/reduce-uninit-order.json)).
- **Tests that tested nothing.** The stored kernel for K17 had never compiled, and the runner counted that as "unchanged" (E9). The solver fuzzer never reached the new rule for constants, and found none of five planted defects (E10). Both are fixed, and all five are found now.
- **Remaining.** One mutant of `softmax` with an init of `recip_tile` for other template arguments is still a definite violation. The library forbids this, but the loaded constants are the same.

## 2026-12-24, false findings in production kernels

- **Question.** Which findings in the TTNN corpus are real? Each one was compared with the source of the kernel and with its buffer formats.
- **Finding.** Three of them were false. In `conv_bmm_tilize`, the last block goes to another buffer (P8). In both `sdpa` variants, the kernel swaps buffers of one format (P9).
- **Change.** The solver keeps a branch condition that both sides of a merge imply, and it knows the numbers that a merged or chosen value can hold.
- **Evidence.** 80,000 solver seeds on the way to the final version, none wrong. The generator now makes tables that are indexed with merged and chosen numbers. It finds all four errors that were planted in the new rules, in 1 to 669 of 6,000 programs.
- **Result.** Labelled kernels are unchanged. `topk` is now satisfied on the math thread, checked by hand: each copy is configured for the format of its buffer. The solver needs less time, because fewer impossible paths are followed: the slowest context fell from 0.84 s to 0.33 s on Wormhole and from 0.90 s to 0.40 s on Blackhole.

## 2026-12-24, independent review

- **Question.** Does an engineer who did not write the engine find wrong answers?
- **Finding.** An independent reviewer reported eight defects of revision d0ce911: seven wrong `satisfied` answers and an unclear message. The fuzzers had missed all of them. They lie in contracts and in rules that the oracle of the fuzzer does not model.
- **Main cause.** Several rules assumed that code without a description does nothing. For the tiles in the destination register, for functions without a contract, for writes before the startup and for kernels without an end, the default is now "unknown".
- **Change.** K18 to K25 and K27 in [ISSUES.md](ISSUES.md), each with a regression kernel. A suspicion of the reviewer led to K26. SFPU code is now checked by the addresses in its instructions, which covers functions without a contract.
- **Cost in precision.** TTNN: 4 of 972 contexts changed from `conditional` to `undecided` (`softmax`). LLK corpus: 86 math contexts changed from `satisfied` to `incomplete`, because they use functions without a contract, mainly `transpose_dest`.

## 2026-12-24, campaigns on kernels and on the solver

- The campaign on revision 2ed019e checked 16,000 generated kernels, 1,592 mutants of TTNN kernels and 200 seeds of relations. It led to K8 to K17.
- Mutating the solver itself shows what the tests can find. Of 59 defects that were put into the engine, 52 fail a unit test, and the fuzzer finds two more. Three got a new test. Two change no answer.
- Coverage-guided fuzzing of the log, contract and instruction readers found no crash in 13 million runs.
- Unit tests, 300 solver seeds and 283 real contexts, each in both output formats, ran without a report of AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer.

## 2026-12-24, registers at each instruction

- **Question.** Can the analysis find operations that destroy a value which another operation keeps in an SFPU data register?
- **Finding.** `cumsum_tile` and `ema_tile` keep their result in `LReg[4]` to `LReg[7]`. `mul_int_tile` or `exp_tile` in between destroys it, and all 4 such kernels give wrong tiles on both simulators. The tool called them satisfied. `negative_tile` leaves the registers alone, and its 2 kernels are right.
- **Change.** The decoder reports data registers. Shared registers are now checked at the instruction that reads them, and loads count from the instruction on. Before, an operation had one requirement at its start and one load at its end. The solver decides paths itself, so the special code for them is gone.
- **Result.** No verdict of the Wormhole corpus changed. On Blackhole one `recip_tile` became undecided and was then settled by a contract entry with a reason. The solver takes 3.4 s for 489 Wormhole contexts (4.9 s before) and 3.5 s for 483 Blackhole contexts (4.7 s before), summed over all contexts.
- **Second finding.** The SFPI compiler records SFPU loops in replay slots. An outlined function can overwrite the slots of `matmul_init`, and the next product is wrong. The analysis now treats SFPI code as a possible load of every slot. This changes no verdict in either corpus. The confirmed kernel is undecided, and so is its correct inlined form.

## 2026-12-24, contracts for packer masks and fast tilize, reference interpreter

- An independent interpreter and a fuzzer check the solver. 30,000 seeds on the merged engine gave one false violation (S15), no missed violation and no crash.
- Contracts cover the edge masks of a reduction, fast tilize on both architectures, `binop_with_scalar` and the packer relu. Incomplete Wormhole contexts fell from 50 to 9 of 489.

## 2026-12-24, SFPLOADMACRO

- **Question.** Does the analysis hold for kernels as they run on a device? The corpus was captured with `TT_METAL_DISABLE_SFPLOADMACRO=1`, because the simulator does not support the instruction.
- **Finding.** The prototype and the first port report `satisfied` for a kernel that initializes `max` and fast `exp` once and then runs both in a loop. The second init replaces the SFPLOADMACRO templates of the first.
- **Evidence.** On a Blackhole card the wrong kernel gives other data than the kernel that initializes each operation before use. The first tile even differs between runs. The right kernel is stable under five schedules. Data: [evidence/sfploadmacro-templates-blackhole.json](evidence/sfploadmacro-templates-blackhole.json).
- **Change.** SFPCONFIG destinations 0 to 8 are shared registers. The analysis follows `LReg[0]` to learn the content of a sequence and derives the templates and options that it uses.
- **Result.** The kernel is a violation on both architectures. With SFPLOADMACRO enabled, 3 of 489 and 4 of 483 contexts differ from the run without it, all by undecided register checks of `reduce`.
- **Rejected on the way.** Treating every template and the options as used gave 7 false reports on labelled kernels and one on `reduce` (`min_h`) of each architecture. The options matter only if a sequence stores or delays something.

## 2026-12-24, engine in the production tree

- Contracts are attached to the headers in memory. Nothing is written to the TT-Metal tree, and no script runs before the tool.
- All violations of the prototype on both corpora are found. 435 of 489 Wormhole contexts give the same sites. The other differences come from effects that the prototype ignored or from seats and teardowns that it lost.
- Naming the registers behind the operand fields raised the contexts with a satisfied configuration from 220 to 416 (Wormhole) and from 304 to 395 (Blackhole).
- Labelled kernels: no thread labelled as violated is missed. The known differences are in `tests/contract/exceptions.json`.
- Results do not depend on the state of the allocator: 972 of 972 are byte-identical in a second run with other allocation settings.
- The effect table covers all 128 Wormhole and 137 Blackhole opcodes. See [HARDWARE_EFFECTS.md](HARDWARE_EFFECTS.md).

## 2026-12-24, reproducible environment

- Portable corpus with 5,766 contexts, labelled kernels, one environment script and a CI workflow. The state before the port is in [BASELINE.md](BASELINE.md).
