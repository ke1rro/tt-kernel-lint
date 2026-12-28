# Validation report

This report describes how `tt-contract-check` was tested before the pull request into `feat/unified-verification`, and what the tests found. The method is in [FUZZING_AND_ADVERSARIAL_VALIDATION.md](FUZZING_AND_ADVERSARIAL_VALIDATION.md), the defects are in [ISSUES.md](ISSUES.md), and the limits are in [KNOWN_LIMITATIONS.md](KNOWN_LIMITATIONS.md).

## Tested revision

| Item                 | Value                                                                                                   |
| -------------------- | ------------------------------------------------------------------------------------------------------- |
| Revision of the tool | `2c3f8d5`                                                                                               |
| TT-Metal             | submodule at `07fac6de536e`                                                                             |
| SFPI                 | 7.90.0                                                                                                  |
| LLVM and Clang       | 20.1.8                                                                                                  |
| Machine              | 96 hardware threads, Ubuntu 22.04, a pod with 64 GiB of memory                                          |
| Card                 | Blackhole p150b, firmware bundle 19.17.1.0, TT-Metal `d80d9482a41`, three days older than the submodule |
| Simulator            | ttsim v1.20.0 (`b2bae786d7e`) for both architectures                                                    |

All results in the section "Final campaign" belong to this revision. Results of other revisions are marked. Later commits change documents, the oracle of the generated kernels (E16) and one regression test, but not the tool.

## Kinds of evidence

The four kinds are never mixed in one number.

| Kind          | What it can show                                                                       | Wormhole                        | Blackhole           |
| ------------- | -------------------------------------------------------------------------------------- | ------------------------------- | ------------------- |
| physical card | a labelled defect changes tiles, and an accepted kernel gives right ones               | **none, no card was available** | yes                 |
| simulator     | the same, as far as the simulator implements the instruction                           | yes                             | yes                 |
| compiled code | what the SFPI compiler and Clang make of a kernel, which instructions an init programs | yes                             | yes                 |
| model         | the solver agrees with an independent interpreter of the rules                         | same rules for both             | same rules for both |

## Final campaign

The campaign ran on 2026-12-27 and 2026-12-28 in 2 hours and 35 minutes with 78 jobs. All 57 batches finished, without a timeout. [evidence/final-campaign.json](evidence/final-campaign.json) has the complete summary. Every generated kernel compiled. `tt-contract-check` had the SHA-256 `aca5d91f09633c57f92b044956b938527a8d6a55dfc428b4cc820cfeb2ea0a21`.

| Part                 | Input                                                                                 | Result                                                                                                                                          |
| -------------------- | ------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------- |
| Generated kernels    | seeds 4001 to 6000 in four configurations, 16,000 kernels, half of them with a defect | no confirmed wrong satisfied verdict, no definite violation for a right kernel, three possible violations for two right kernels and one variant |
| Relations            | seeds 301 to 400, 16,800 comparisons of seven kinds                                   | all hold                                                                                                                                        |
| Mutants, development | 1,592 changed TTNN kernels, 26 of them do not compile                                 | see below                                                                                                                                       |
| Mutants, holdout     | 1,434 changed TTNN kernels, 29 of them do not compile                                 | see below                                                                                                                                       |
| Source formats       | 17,882 kernels, every pair of formats                                                 | no wrong answer                                                                                                                                 |
| Copies               | 4,056 kernels                                                                         | no wrong answer                                                                                                                                 |
| Solver               | 100,000 functions from seed 8,600,000                                                 | one missed violation with a known cause, one function not supported                                                                             |
| Corpora              | 5,766 contexts                                                                        | the verdicts of the table "Real kernels"                                                                                                        |
| Sanitizers           | unit tests, 300 solver seeds, 162 contexts                                            | no report                                                                                                                                       |
| Input readers        | three readers, 60 seconds and about 650,000 inputs each                               | no crash, leak or timeout                                                                                                                       |

### Generated kernels

Each property of each thread is judged on its own. The table has the labels of the run, except that seed 4887 is already moved to the last row.

| Label                      | Answer                                           | Judgements |
| -------------------------- | ------------------------------------------------ | ---------- |
| holds                      | proved                                           | 125,854    |
| holds                      | not decided, or unsupported and said so          | 3,007      |
| holds                      | the report belongs to a defect in another thread | 28         |
| holds                      | possible violation                               | 3          |
| broken                     | found                                            | 10,455     |
| broken                     | not decided                                      | 617        |
| not settled by the sources | any                                              | 4,207      |

- **One label was wrong.** The campaign first counted a false negative, seed 4887. The oracle took a tile that combines a reduced and a whole tile for a whole one (E16). The label is now unknown. The oracle was corrected after the run, in `ba20dee`, and all 16,000 kernels were labelled again: 15,999 are the same, and three labels changed to unknown. The three seeds ran again. The tool did not change. This correction followed an answer of the tool, so it is weaker evidence than a label that was right before.
- **The three possible violations** are on paths that no input takes. The kernels test an argument, and later loop over it. The tool does not connect both. If the other value of the argument is excluded, the answers for both seeds, 5816 and 5931, are satisfied.

### Mutants

| Label      | Answer                                  | Development | Holdout |
| ---------- | --------------------------------------- | ----------- | ------- |
| invalid    | found                                   | 687         | 555     |
| invalid    | not decided, or unsupported and said so | 71          | 100     |
| invalid    | the original already has a violation    | 4           | 0       |
| invalid    | **satisfied**                           | 2           | 0       |
| equivalent | satisfied                               | 316         | 364     |
| equivalent | not decided, or unsupported and said so | 51          | 56      |
| equivalent | the original already has a violation    | 60          | 62      |
| equivalent | **definite violation**                  | 1           | 0       |
| unknown    | any                                     | 374         | 268     |

- The two invalid mutants that were satisfied are K31. All buffers have the same format, and the missing reconfiguration only changes what a broadcast does to the sign of -0.0. The library does not say which behaviour is meant.
- The definite violation for an equivalent mutant is K17. The mutant swaps two inits in `softmax.cpp`. `recip_tile` then reads constants that another variant of its init loaded with equal values.
- The tool called 214 mutants satisfied whose label is unknown. They are listed in [evidence/mutant-survivors.json](evidence/mutant-survivors.json). 119 of them only repeat `tile_regs_acquire`.

### Solver

The missed violation is seed 8669498. LLVM moved the debug location of a call into another function, and the tool finds the operation of an instruction by its location. With the original location, the answer is right. This is described in [KNOWN_LIMITATIONS.md](KNOWN_LIMITATIONS.md).

### Criteria

They were written before the first campaign, in [FUZZING_AND_ADVERSARIAL_VALIDATION.md](FUZZING_AND_ADVERSARIAL_VALIDATION.md).

| Criterion                                                             | Result                                                                                                              |
| --------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------- |
| 1. No confirmed false negative and no definite false positive is open | **not met.** K17 is open and occurred once in 3,026 mutants. K5, K9, K31 and the moved debug locations are open too |
| 2. Every other false positive has a root cause                        | met                                                                                                                 |
| 3. At least 99% of the kernels compile                                | met, 100%                                                                                                           |
| 4. No timeout                                                         | met                                                                                                                 |
| 5. Invalid survivors have a root cause, others are listed             | met                                                                                                                 |
| 6. The stored regressions give the expected answers                   | met                                                                                                                 |

## Regression tests

| Test                     | Content                                                                                                                                            | Result                                                                                                                                                |
| ------------------------ | -------------------------------------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------- |
| CTest                    | 16 entries: 198 C++ tests, six Python test files, the labelled kernels with both checkers, 2,000 solver seeds, short runs of kernels and relations | all passed                                                                                                                                            |
| Stored regressions       | 295 entries, one for each kernel and variant that once had a wrong answer or guards a rule, on both architectures where they apply                 | all as expected                                                                                                                                       |
| Planted defects          | about 90 defects, each put into one rule for formats, copies or the start of the FPU, over several rounds                                          | each one makes at least one stored regression fail. The last round, with 43 defects in the rules that changed after R7, ran on the rules of `2c3f8d5` |
| clang-format, clang-tidy | all C++ files that differ from `feat/unified-verification`                                                                                         | no finding, no suppression                                                                                                                            |

## Real kernels

The corpora are JIT contexts that were captured from TT-Metal. A context is one thread of one variant.

| Verdict                         | TTNN, 972 contexts | LLK tests, 4,794 contexts |
| ------------------------------- | ------------------ | ------------------------- |
| satisfied                       | 265                | 1,101                     |
| conditional                     | 642                | 2,936                     |
| incomplete                      | 21                 | 506                       |
| undecided                       | 19                 | 98                        |
| violation or possible violation | 25                 | 132                       |
| cannot be compiled              | 0                  | 21                        |

Every violation was looked at:

- **TTNN** ([evidence/ttnn-findings.json](evidence/ttnn-findings.json)): 20 places in six kernels. Fifteen break a rule of the circular buffer API without a wrong result in the tests, for example a pop of more tiles than were waited for. Three are in variants that were compiled without buffers, and two need a loop that runs zero times.
- **LLK tests** ([evidence/llk-findings.json](evidence/llk-findings.json)): 64 contexts of `reconfig.cpp` and 58 of three reductions have a defect that gives wrong numbers under conditions that their tests do not create. The card shows the effect of both kinds. Four contexts of `compute_kernel_sentinel.cpp`, five of `sdpa_chunk_compile_limits.cpp` and one of `reconfig_srca_2_0.cpp` have no effect on a result.
- The 21 contexts that cannot be compiled fail a `static_assert` that TT-Metal violates on purpose.

About 65 operations of TTNN were also captured on each simulated chip during review R7. The tool reported five of them. All five give wrong tensors on the card ([evidence/ttnn-integers-blackhole.json](evidence/ttnn-integers-blackhole.json)): `transpose`, `permute`, `untilize` and `clone` of uint8, and `max` of uint32 over the height.

## Hardware

### Card, Blackhole only

`run_card.py` runs reviewed kernels with a time limit, never generated ones. The last run had 61 cases with 128 kernels, five launches each ([evidence/card-suite-blackhole.json](evidence/card-suite-blackhole.json)). All launches of a kernel gave equal tiles. All 39 kernels with a defect gave wrong tiles, and every kernel that should agree with its reference did.

| Kind of defect                                                   | Wrong elements of 1,024 on the card                                                                                                                      | What it is                                        |
| ---------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------- |
| stale format or stride of the packer                             | 704                                                                                                                                                      | wrong numbers                                     |
| edge masks of a reduction left on, or missing over an older tile | 495 to 1,020                                                                                                                                             | wrong numbers                                     |
| lost value in an SFPU data register                              | 256 in each of two tiles                                                                                                                                 | wrong numbers                                     |
| replay slots overwritten by the compiler                         | 1,024                                                                                                                                                    | wrong numbers                                     |
| address mode of another SFPU operation                           | 1,024                                                                                                                                                    | wrong numbers                                     |
| missing cleanup after `tilize` and `reduce`                      | 928 and 944                                                                                                                                              | wrong numbers                                     |
| wrong format or integer flag in the math thread                  | 32 of 32 results to 1,024                                                                                                                                | wrong numbers                                     |
| sign of -0.0 lost                                                | 1,024 of 1,024 negative zeros                                                                                                                            | lost sign                                         |
| `fp8_e4m3` copy with the wrong zero flag                         | 79, all zeros of the tile                                                                                                                                | each zero becomes 2^-15                           |
| address mode left by the previous program                        | a sum of 1,032 instead of 1,024 in a separate experiment ([evidence/address-mode-at-start.json](evidence/address-mode-at-start.json))                    | wrong numbers that depend on the previous program |
| SFPLOADMACRO template of another operation                       | other data in a separate experiment, not in the suite ([evidence/sfploadmacro-templates-blackhole.json](evidence/sfploadmacro-templates-blackhole.json)) | wrong numbers that differ between runs            |

One case is left out of the suite. After repeated launches of the kernels with two sections, the card hung until it was reset with `tt-smi -r`. Which launch hung was not determined.

### Simulators

2,159 kernels per chip compare the oracle for source formats with the simulator, both with the LLK of the submodule ([evidence/source-formats-simulators.json](evidence/source-formats-simulators.json)). No answer contradicts the oracle. Only 531 kernels on Wormhole and 738 on Blackhole have tiles that can be compared. The simulator refuses the others, or their reference does not work with it.

### Wormhole

No Wormhole card was available, so no statement about Wormhole rests on hardware. Its rules rest on the ISA documentation, the compiled device code and the simulator. The rules that the simulator cannot test are listed in [KNOWN_LIMITATIONS.md](KNOWN_LIMITATIONS.md).

## Independent review

Ten reviews were done by an agent that did not write the code and could only read it. Each finding needed a kernel that reproduces it, and evidence that does not come from the contracts.

| Review     | Subject                                                      | Result                                                                                                                                                                                    |
| ---------- | ------------------------------------------------------------ | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| R1         | the engine                                                   | K18 to K29, all fixed                                                                                                                                                                     |
| R2, R3, R4 | fixes for data formats, constants and reductions             | K35 to K40, all fixed                                                                                                                                                                     |
| R5         | rules for formats and copies                                 | K41 to K45, all fixed                                                                                                                                                                     |
| R6         | the fixes of R5                                              | K46 to K54, all fixed                                                                                                                                                                     |
| R7         | the fixes of R6                                              | K55 and K56, both fixed. No wrong violation in about 65 operations of TTNN                                                                                                                |
| R8         | the fixes of R7                                              | K57, fixed: reductions, products and sums that do not name their buffers                                                                                                                  |
| R9         | the fix of K57, and every other operation of the math thread | one gap in the fix of K57, and K58 to K60, all fixed. K58 was a definite violation for right kernels                                                                                      |
| R10        | K57 to K60                                                   | no finding in 25 right kernels and 25 variants of products. Four findings that need a raw register write, a function below the LLK API or a wrong template argument, all fixed (K59, K61) |

**The fixes after R10 were not reviewed again.** They change the contracts of fast tilize, and move two hooks one function deeper. They were checked with the kernels of the review, twelve new regression entries, ten planted defects and both corpora, where no verdict and no finding changed.

Reviews R7 to R10 all found another way around the rules for formats. After R9, every function of the library that starts the FPU was listed, and those below the API now report a gap when a kernel calls them directly. R10 found two that were missing in this list. It cannot be ruled out that others exist, although no further one is known except those in [KNOWN_LIMITATIONS.md](KNOWN_LIMITATIONS.md).

## Defects of the tests themselves

A test can only find what its oracle knows. The oracles were wrong several times (E7 to E16 in [ISSUES.md](ISSUES.md)). Twice they repeated an error of the rule that they check, because the same author wrote both. The answers were corrected from the ISA documentation and measurements, not from the answers of the tool. This is why the campaign alone is not a proof.

## What was not tested

- Wormhole hardware.
- TT-Metal revisions other than the two above. The contracts and the instruction table are checked against the headers of the submodule.
- Kernels that need more than one core, and the order of threads.
- The continuous integration of the repository. It is deferred by the owner, so all tests ran on one machine.

## Reproduce

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DTTKL_BUILD_TESTS=ON \
  -DCMAKE_C_COMPILER=clang-20 -DCMAKE_CXX_COMPILER=clang++-20
cmake --build build && ctest --test-dir build -j 16 --output-on-failure
python3 tests/corpus/unpack.py corpus/ttnn --suite ttnn
python3 tests/corpus/unpack.py corpus/llk --suite llk
python3 tests/contract/fuzz/campaign.py results --build build --corpus corpus --jobs 64
```

The campaign records the revision and the hashes of both programs, continues after an interruption, and refuses to mix revisions. [FUZZING_AND_ADVERSARIAL_VALIDATION.md](FUZZING_AND_ADVERSARIAL_VALIDATION.md) has the commands for the sanitizers and the input readers. The runs on the card need `run_card.py` and a Blackhole card.
