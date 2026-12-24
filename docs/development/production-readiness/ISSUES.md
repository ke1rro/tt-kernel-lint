# Issues

States: **confirmed** (reproduced by a test or by reading the code), **suspected** (not yet reproduced), **fixed** (with a regression test).

## Soundness

| ID  | Issue                                                                                                                                                                    | State | Test                                                                                                                     |
| --- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------ | ----- | ------------------------------------------------------------------------------------------------------------------------ |
| S1  | `PropertyState::Join` keeps `silent` and `covered` of one side only. If they differ, effects or reports can be lost                                                      | fixed | `SilentZones.DoNotHideTheOtherPath`; states with different depths stay apart                                             |
| S2  | `kSilentPop` and `kContractPop` below zero wrap around and silence everything after                                                                                      | fixed | `SilentZones.EndTheAnalysisOfAnUnbalancedLoop`, `SurviveDeepNesting`; an end without a start is a gap                    |
| S3  | Writes to SFPU constants or replay slots outside every contract leave the owner unchanged, also with `--distrust-unreported`                                             | fixed | unreported writes are steps of the solver, compared with the reference interpreter                                       |
| S4  | A contract with `kForgetUnits` forgets the units when it is entered. An `init` of a callee can then seat an operation that later code of it changes                      | fixed | the operation was removed with the engine that used it                                                                   |
| S5  | Inline assembly other than `.ttinsn` and `sw` is ignored                                                                                                                 | fixed | unknown assembly is a coverage gap                                                                                       |
| S6  | Tensix opcodes without a case in the decoder count as harmless                                                                                                           | fixed | `HardwareEffectTest`, every opcode                                                                                       |
| S7  | Volatile stores to an address that cannot be resolved are ignored                                                                                                        | fixed | untraced stores are a coverage gap                                                                                       |
| S8  | Owners are 16-bit hashes of template arguments. A collision hides a violation                                                                                            | fixed | owners are names                                                                                                         |
| S9  | A silenced site counts as satisfied. A hook that no state reaches is not reported at all                                                                                 | fixed | both are counted in the report, and a silenced requirement makes the configuration `incomplete`                          |
| S10 | Operations that share SFPLOADMACRO templates, sequences or options were reported as satisfied. The corpus hid it because it was captured with SFPLOADMACRO disabled      | fixed | `registers/add_max_exp_fast_once`, confirmed on a Blackhole card                                                         |
| S11 | The blocking store `sw $0, ($1)` was decoded with address and value swapped                                                                                              | fixed | corpus only                                                                                                              |
| S12 | The optimizer merged the hooks of two branches, and the merged call lost its place                                                                                       | fixed | corpus only                                                                                                              |
| S13 | Operations that keep a value in `LReg[0]` to `LReg[7]` were satisfied although another operation ran in between. 4 of 4 wrong kernels were affected on each architecture | fixed | `kernels/running_total`, `kernels/running_average`, both simulators                                                      |
| S14 | Loads of shared registers were collected at the end of an operation. A load on one path only counted for all paths or for none                                           | fixed | registers are checked at each instruction                                                                                |
| S15 | SFPMOV with modifier 8 copies a sequence. It was treated as running it, which gave a false violation                                                                     | fixed | found by the solver fuzzer, seed 500199                                                                                  |
| S16 | The SFPI compiler records SFPU loops in replay slots by itself. The analysis did not know, so a kernel with a wrong product was satisfied                                | fixed | `kernels/compiler_recording`, both simulators                                                                            |
| S17 | The text report read past the call stack of an event that lies inside the library completely                                                                             | fixed | `PrintText.AcceptsRelatedEventsWithoutAKernelFrame`, AddressSanitizer                                                    |
| S18 | A branch that a known value decides was not remembered, so merging states lost it. `multi_block_compute` had a false possible violation                                  | fixed | `Conditions.AreRememberedInTheFirstIteration`                                                                            |
| S19 | A macro template word or a replay slot with unknown content counted as harmless or as a normal recording                                                                 | fixed | `MacroOperations.MayIssueAnythingIfAWordIsNotKnown`, `MayRecordAnythingIfAWordIsNotKnown`, `MayRecordTheWordsThatFollow` |

## Defects of the prototype (U1 to U12)

All twelve are fixed. These tests fail without the fix or contain the kernel that the prototype judged wrongly. The first group is in `tests/cpp/contract/soundness_test.cpp`.

| ID  | Test                                                                                                               |
| --- | ------------------------------------------------------------------------------------------------------------------ |
| U1  | `OpaqueCalls.ReplaceTheirPreviousResult`                                                                           |
| U2  | `Conditions.DoNotOutliveTheirOperands`, `Conditions.AreForgottenWherePathsMeet`                                    |
| U3  | `Numbers.KeepCountsThatDoNotFitTheOtherOperand`                                                                    |
| U4  | `Numbers.KeepAllBitsOfAWideSwitch`                                                                                 |
| U5  | `SharedRegisters.MayBeReadByAWordThatIsNotConstant`                                                                |
| U6  | `SharedRegisters.MayBeReadByAnOpaqueCall`                                                                          |
| U7  | `SharedRegisters.AreNotLoadedForSureByOnePath`                                                                     |
| U8  | `SharedRegisters.HaveOneOwnerPerReplaySlot`                                                                        |
| U9  | `SharedRegisters.AreReadWhenTheRecordingRuns`                                                                      |
| U10 | `SharedRegisters.DependOnTheTemplateArgumentsOfTheirOwner`, labelled kernel `registers/add_exp_exp_fast_init_once` |
| U11 | labelled kernels `kernels/block_*`, regression kernel `tilize_short_wait`                                          |
| U12 | labelled kernels `kernels/library_assertion*`                                                                      |

## Found by the kernel campaign (K1 to K17) and the independent review (K18 to K24)

The regression kernels are in `tests/contract/fuzz/regressions/`.

| ID  | Issue                                                                                                                                                                              | State          | Test                                                                        |
| --- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | -------------- | --------------------------------------------------------------------------- |
| K1  | The SFPI compiler records SFPU loops in replay slots by itself, see S16                                                                                                            | fixed          | `kernels/compiler_recording`                                                |
| K2  | Clang rejects a lambda attribute of `polygamma_tile` on Blackhole, see V2                                                                                                          | fixed          | `lambda_attribute`                                                          |
| K3  | A pack beyond the reserved tiles was satisfied, because the position of the packer was not counted                                                                                 | fixed          | `pack_beyond_reserved`                                                      |
| K4  | An SFPU operation without its init was satisfied, because a missing init left the address modes unchecked                                                                          | fixed          | `sfpu_without_init`                                                         |
| K5  | A format change after an init is a definite violation of the published contract. The device code is the same with a second init                                                    | **open limit** | `format_after_init`, `format_after_transpose_init`                          |
| K6  | A second `uninit` was a false violation                                                                                                                                            | fixed          | `uninit_twice`, `pack_untilize_uninit_twice`                                |
| K7  | A missing `compute_kernel_hw_startup` was satisfied                                                                                                                                | fixed          | `reduce_without_startup`                                                    |
| K8  | `reduce_init` before the pack of an ordinary tile was satisfied                                                                                                                    | fixed          | `pack_under_later_mask`                                                     |
| K9  | A reconfiguration that lets a copy drop the sign of zero was satisfied                                                                                                             | fixed          | `zero_flag_same_format`, `zero_flag_other_format`                           |
| K10 | A section that is not ended or not released was satisfied                                                                                                                          | fixed          | `missing_commit`, `missing_release`                                         |
| K11 | Address modes that another SFPU operation left behind were not checked                                                                                                             | fixed          | `address_mode_of_topk`                                                      |
| K12 | An ordinary tile beside a reduced one was satisfied under the edge masks                                                                                                           | fixed          | `pack_beside_reduced_tile`                                                  |
| K13 | `pack_init` for another format was satisfied, because its contract omits a register that it writes                                                                                 | fixed          | `pack_init_of_other_format`                                                 |
| K14 | A tilize that waits for too few pages of row-major data was satisfied                                                                                                              | fixed          | `tilize_short_wait`                                                         |
| K15 | The edge masks were checked against the wrong section if the math thread is ahead of the pack thread                                                                               | fixed          | `pack_section_before_reduction`                                             |
| K16 | `rand_tile` and `copy_dest_values` over a reduced tile were not seen                                                                                                               | fixed          | `pack_random_over_reduction`, `pack_copy_over_reduction`                    |
| K17 | An SFPU operation relies on constants that another operation loaded with equal values. The tool compares owners, not values, and reports a violation                               | **open limit** | campaign seeds 1485 and 1690                                                |
| K18 | A tile that an SFPU binary operation or a function without a contract wrote was satisfied under the edge masks. Math code that no contract describes now makes the section unknown | fixed          | `pack_binary_beside_reduction`, `pack_custom_result_under_mask`             |
| K19 | A result of a row reduction was satisfied under the edge masks of another dimension                                                                                                | fixed          | `pack_under_mask_of_other_dimension`                                        |
| K20 | `read_tile_value` and `get_tile_address` without a wait for the tile were satisfied                                                                                                | fixed          | `read_value_without_wait`                                                   |
| K21 | A function without a contract was satisfied inside every operation scope, although a scope tracks only registers of the SFPU. Now only scopes with nothing but SFPU code count     | fixed          | `block_reduction_with_stale_init`                                           |
| K22 | A write that no contract covers was not reported if it runs before the startup function                                                                                            | fixed          | `write_before_startup`                                                      |
| K23 | A kernel that never ends was satisfied, although its sections are only compared at the end                                                                                         | fixed          | `endless_kernel`                                                            |
| K24 | SFPU code that reaches past the tile it is called with was satisfied beyond the section. Now the address of each SFPU load and store counts                                        | fixed          | `mask_tile_beyond_section`, `sort_beyond_section`, `average_beyond_section` |

## Precision

| ID  | Issue                                                                                                                                                                                                                     | State      |
| --- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ---------- |
| P1  | `matmul_init` and `mac_tile_init` once each and both operations afterwards are undecided, although their replay slots are disjoint                                                                                        | open limit |
| P2  | `unary_max` and similar operations were undecided because of a register that SFPI copies to itself                                                                                                                        | fixed      |
| P3  | The compiler may record any replay slot in SFPU code. A `matmul` or row reduction that is initialized once is therefore undecided after each SFPU operation                                                               | open limit |
| P4  | Two paths that end in the same property state are merged, and the reasons why each path was taken are lost. A later test of the same argument may then keep an impossible path (campaign seed 995, `multi_block_compute`) | open limit |

## Coverage

| ID  | Issue                                                                                                                                                                                                           | State      |
| --- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ---------- |
| V1  | `reduce_init` and `reduce_uninit` change the PACK edge masks without a hook. A pack after a reduction without cleanup is not found                                                                              | fixed      |
| V2  | `polygamma_tile` on Blackhole: Clang rejects `ckernel_sfpu_polygamma.h:74`, the SFPI compiler accepts it. The tool ended with an error. Test: `kernels/polygamma`                                               | fixed      |
| V3  | `transpose_dest` and several functions in `experimental/` publish only `unsupported()`. The tool answers `incomplete` for them. 86 contexts of the LLK corpus changed from `satisfied` to `incomplete` with K21 | open limit |

## Reproducibility

| ID  | Issue                                                                                                                                                     | State     |
| --- | --------------------------------------------------------------------------------------------------------------------------------------------------------- | --------- |
| E1  | Prototype scripts contain `/home/user/ttkl-env` and need overlays written by a Python script                                                              | fixed     |
| E2  | `evaluate.py`, `api_kernels.py` and `r_kernels.py` import `docs/probe.py`, which is not in git                                                            | confirmed |
| E3  | The corpus of captured JIT contexts exists only on one server                                                                                             | fixed     |
| E4  | `build_*` in `.gitignore` hides source files with such names                                                                                              | confirmed |
| E5  | Tools linked the static `LLVMSupport` next to the shared LLVM library. Floating-point constants in the IR then changed their type. Now one copy is linked | fixed     |
