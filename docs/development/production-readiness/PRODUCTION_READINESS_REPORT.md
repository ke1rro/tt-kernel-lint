# Production readiness

This page says what `tt-contract-check` can be used for, what a result means, and what is still open. The evidence is in [VALIDATION_REPORT.md](VALIDATION_REPORT.md) and [BENCHMARK_RESULTS.md](BENCHMARK_RESULTS.md).

## Assessment

The tool can be used to find defects in compute kernels, if a developer reads each finding. It is not a proof that a kernel is right, and it should not block a merge on its own. The final campaign on `2c3f8d5` found no new defect in the tool.

One criterion that was set before the tests is not met: no definite violation for a right kernel may be open. Three rare cases are known and documented (K5, K9 and K17 in [KNOWN_LIMITATIONS.md](KNOWN_LIMITATIONS.md)). None of them occurs in the 972 captured contexts of TTNN. K17 occurred once in 3,026 changed TTNN kernels, and none of them in 16,000 generated ones.

| Use                                                                                | Assessment                                                                                  |
| ---------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------- |
| Report defects of Blackhole compute kernels to a developer, who reads each finding | supported                                                                                   |
| The same for Wormhole                                                              | supported, but no rule was confirmed on Wormhole hardware                                   |
| Block a merge on exit status 1                                                     | not recommended, because of the three open cases and because many threads are `conditional` |
| Take `satisfied` as a proof that a kernel computes the right numbers               | not supported. The tool does not check numbers                                              |
| Replace the LLK Sanitizer or tests on a device                                     | not supported, and not a goal of this release                                               |

## What the tool does

It compiles each captured JIT context to LLVM IR, attaches the contracts of the LLK functions in memory, and follows an abstract state of the hardware along every path. [ARCHITECTURE.md](ARCHITECTURE.md) describes the stages. It checks four properties of each compute thread: `configuration`, `windows`, `shared-registers` and `assertions`. [SUPPORTED_PROPERTIES.md](SUPPORTED_PROPERTIES.md) lists the rules.

## What a verdict guarantees

| Verdict              | Guarantee, if the assumptions hold                                                                |
| -------------------- | ------------------------------------------------------------------------------------------------- |
| `satisfied`          | no path of the control flow graph breaks a supported rule, and nothing in the thread was left out |
| `conditional`        | the same, if the named inputs of the host have fitting values                                     |
| `incomplete`         | the thread contains code that no contract describes. The report names it                          |
| `undecided`          | the analysis was not precise enough. This is no statement about the kernel                        |
| `violation`          | a rule is broken whenever the place is reached                                                    |
| `possible-violation` | a rule is broken on some path of the control flow graph. Whether real data takes the path is open |

The argument has three parts:

1. **The solver over-approximates.** It is a data-flow analysis with a finite number of states for each block. A join gives "unknown" where the sides differ, and "unknown" never satisfies a rule. An independent interpreter checks this on generated functions, but there is no formal proof.
2. **The instruction table is complete.** Every opcode of both architectures has a row, and a test compares the table with `ckernel_ops.h`. A word that is only partly known has every effect that the unknown bits allow.
3. **The contracts are right.** This is an assumption. They were written by hand from the headers and the ISA documentation, and compared with compiled code, simulators and a card. Most defects that the reviews found were in this part. [KNOWN_LIMITATIONS.md](KNOWN_LIMITATIONS.md) lists every assumption with its consequence.

## Architectures

|                                       | Wormhole                         | Blackhole                        |
| ------------------------------------- | -------------------------------- | -------------------------------- |
| compiles the captured kernels of TTNN | 489 of 489 contexts              | 483 of 483 contexts              |
| instruction table and contracts       | complete for the supported scope | complete for the supported scope |
| compared with a simulator             | yes                              | yes                              |
| compared with a card                  | **no**                           | yes, p150b                       |

## Correctness improvements in this branch

[ISSUES.md](ISSUES.md) describes every defect with its test. The kinds, compared with `feat/unified-verification`:

| Kind                                                      | Examples                                                                                                                                                                                                                                                                          |
| --------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| defects that the tool missed in every kernel of that kind | missing startup (K7), SFPU operation without its init (K4, K30), pack beyond the reserved tiles (K3), section left open (K10), SFPU data registers and address modes of another operation (K11)                                                                                   |
| edge masks of reductions                                  | a mask set too early, on an ordinary tile, for another dimension, or missing over an older tile (K8, K12, K15 to K19, K29, K35, K38)                                                                                                                                              |
| data formats in the math thread                           | a wrong format or flag on either source, integers and short exponents that the FPU or the destination register cannot handle (K36, K37, K41 to K43, K46 to K52, K55 to K57), or another width of the destination register (K60, K61)                                              |
| missing contracts that looked like a proof                | a function without a contract inside an operation, a write before the startup, a kernel that never ends (K21 to K23), a function that starts the FPU without a contract (K59)                                                                                                     |
| violations reported for right kernels                     | format changes that an init does not depend on (K5), equal constants of another operation (K17), order of `reduce_uninit` (K32), width of the destination register (K39), products of blocks and tiles that share an init (K58), swapped buffers and last iterations (P6, P8, P9) |

## Open points

| Point                                                   | Effect                                                                                                                | Blocks the use as a reporting tool                             |
| ------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------- |
| No Wormhole card was used                               | a rule that is wrong for real hardware would stay unnoticed                                                           | no, but findings for Wormhole need more care                   |
| Definite violations for kernels that work (K5, K9, K17) | a developer looks at code that is right. The report names the rule and the instruction, so the case can be recognized | no, but it blocks the use as a gate                            |
| Functions without a contract (V3)                       | `incomplete`, never `satisfied`                                                                                       | no                                                             |
| Most unpack and pack threads are `conditional`          | the reader must check the named inputs                                                                                | no                                                             |
| Contracts belong to one revision of TT-Metal            | a changed header needs a changed contract. The tool refuses a repair that no longer fits                              | no, but every update of the submodule needs a run of the tests |
| No continuous integration                               | a change can break the tool unnoticed                                                                                 | no, deferred by the owner                                      |

## Before each update of TT-Metal

1. Build and run CTest. It compares the instruction table with the new `ckernel_ops.h`. The labelled kernels fail with exit status 2 if a contract names a function or parameter that no longer exists, or if the text of a repair no longer matches.
2. Run `campaign.py`, and compare the corpora with the stored answers.
3. Look at new `incomplete` verdicts. They name functions that need a contract.

[CONTRACT_DEVELOPER_GUIDE.md](CONTRACT_DEVELOPER_GUIDE.md) shows how to add one.
