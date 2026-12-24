# 0. Assessment of the two earlier investigations

Two investigations of `tt-kernel-lint` precede this one. Both are in the repository and were left unchanged.

| Name here   | Location                            | Checker revision  | Where it could run code                    |
| ----------- | ----------------------------------- | ----------------- | ------------------------------------------ |
| **Study A** | `docs/claude-research/01` to `09`   | working prototype | host, SFPI GCC, 3267 captured contexts     |
| **Study B** | `docs/01` to `docs/09`, `README.md` | `4316f5f`         | macOS host, Clang only, no SFPI, no device |

Neither had a simulator with tracing or a device, and neither changed the production analyzer. This study had both, on Wormhole and Blackhole simulators and a Blackhole card. **No Wormhole silicon was available to anyone**, although the assignment assumed it.

Labels used in all documents are defined in [working/00-shared-baseline.md](working/00-shared-baseline.md): [S] source, [I] ISA documentation, [E-host], [E-sim], [E-bh] experiments on host, simulator and Blackhole card, [P] proof, [H] hypothesis, [R] recommendation.

## 1. What was investigated and established

| Subject                    | Study A                                                          | Study B                                                                                  |
| -------------------------- | ---------------------------------------------------------------- | ---------------------------------------------------------------------------------------- |
| Architecture of the linter | JIT log to findings, with the lost information listed per stage  | the same, with an emphasis on context fidelity                                           |
| Mathematical model         | relational and property-simulation domains, measured on a corpus | GEN/KEEP as a transformer class, soundness conditions, limits of convergence             |
| Corpus results             | 154 TTNN findings in groups A to H, 39 failed contexts           | audit of a historical export: 480 attempts, 466 analyzed, 107 keys verified and analyzed |
| Ground truth               | 39 kernel pairs, 707 mutations                                   | 33 controlled probes, host sanitizer as a differential oracle                            |
| Contracts                  | extracted from sanitizer hooks, checked against LLK code         | typed event specification proposed, not built                                            |
| Communication              | credits per buffer, three-thread protocol on real kernels        | bounded model of the example pipeline                                                    |
| Real defect                | PACK format not restored in `reconfig.cpp`                       | EMA rule of the checker is wrong                                                         |

## 2. Conclusions that both support

Both reached these independently. This study confirmed each of them, with the evidence in the last column.

| Conclusion                                                        | Confirmed here by                                                                                            |
| ----------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------ |
| The solver is not the main problem. Its **input events** are      | 58% of its TTNN findings come from two shared helper headers whose direct LLK calls it does not see [E-host] |
| Direct LLK initialization must be modeled                         | trace of the same thread contains the unseen init for 86 of 98 such findings [E-sim]                         |
| Independent state sets cannot express equality between values     | proved: a guard that compares two slots does not distribute ([04](04-formal-foundations.md), Theorem 9) [P]  |
| Finite state is enough for operation identity and local ownership | the same theorem gives the exact class [P]                                                                   |
| Correlated branches need partitions, not a new algebra            | without them 46 instead of 115 clean contexts [E-host]                                                       |
| Unknown effects must not be treated as identity                   | both backends treat them as havoc; the cost is measured in [12](12-experimental-results.md)                  |
| The sanitizer is not a ground truth                               | it reports 8 of 126 correct thread kernels and is silent on a third of the injected faults [E-host]          |
| No wholesale rewrite is justified by the evidence                 | same recommendation, for the reasons in [10](10-architectural-alternatives.md)                               |

## 3. Findings that needed independent validation

| Claim                                                        | Source | Result of the repetition                                                                                                                         |
| ------------------------------------------------------------ | ------ | ------------------------------------------------------------------------------------------------------------------------------------------------ |
| PACK reconfiguration defect in `reconfig.cpp`                | A      | **Confirmed.** 0 of 32 configurations give the right result, 32 of 32 after the fix, on both simulators and on the Blackhole card [E-sim] [E-bh] |
| "71% of TTNN findings come from direct LLK calls"            | A      | **Cause confirmed, number not.** 58% on this corpus. The share depends on which operations a corpus contains [E-sim]                             |
| 33 controlled probes                                         | B      | **Confirmed**, 33 of 33 in three runs [E-host]                                                                                                   |
| ROW init with COL broadcast passes silently                  | B      | **Confirmed** as part of the probes                                                                                                              |
| EMA rule of the checker rejects a correct call               | B      | **Confirmed** as part of the probes                                                                                                              |
| Hook counts 169 (WH) and 321 (BH)                            | A      | **Confirmed**, and incomplete: 24 more hooks in the Compute API and firmware, one of them a real `configure` [S]                                 |
| Kernels with SFPU operations do not build with the sanitizer | A      | **Confirmed.** 56% of WH and 63% of BH corpus programs do not build [E-host]                                                                     |
| `reduce_uninit` has no effect on MATH                        | B      | **Confirmed**, the function body is empty on both architectures [S]                                                                              |
| Repeated `SEMWAIT` is idempotent                             | A      | **Only for identical waits.** On WH a different `SEMWAIT` can replace a latched one [I]                                                          |
| Per-architecture ISA pages of revision `be83310`             | A, B   | most of these paths no longer exist. The pinned revision shares pages and marks differences                                                      |

## 4. Rejected and unresolved hypotheses

**Rejected.**

- *A relational domain helps.* Study A measured 0 changed contexts of 346. The proof gives the reason: a symbolic value that is the same SSA value on both sides already carries the equality ([04](04-formal-foundations.md)).
- *IFDS is the natural next framework.* It needs distributive functions. Snapshot comparison is not distributive (both studies suspected it, Theorem 9 proves it).
- *Contracts can be taken from the sanitizer hooks as they are.* Four hook patterns reject correct kernels and several registers are not stated at all ([02](02-llk-sanitizer-audit.md)). Hooks are a good start and need an audit.
- *GPUVerify's two-thread reduction transfers.* The three compute threads run different programs and have no barrier phases.

**Unresolved, by both and by this study.**

- The rate of real defects in production kernels. All three corpora are test programs.
- Equivalence of SFPI GCC and Clang. This study avoids part of the question by analyzing the same source under both, and does not prove equivalence.
- Per-operation counts of SrcA and SrcB banks, which a proof of progress for the FPU path needs.
- Behaviour on Wormhole silicon.

## 5. What could be reused

| Artifact                                   | Used here as                                                                                                                          |
| ------------------------------------------ | ------------------------------------------------------------------------------------------------------------------------------------- |
| `docs/probe.py` (Study B)                  | imported unchanged by `prototypes/contract/evaluate.py` for the comparison with the linter                                            |
| `docs/pipeline.py` (Study B)               | input of the event-graph theorem, whose verdicts agree on its four variants                                                           |
| Kernel pairs and mutation method (Study A) | method reused with new kernels. The original experiment files are **not in the repository**, so its raw numbers could not be repeated |
| Property simulation (Study A)              | re-implemented over LLVM IR instead of the Clang CFG                                                                                  |
| Hook extraction (Study A)                  | replaced by lowering the hooks themselves, so nothing has to be parsed                                                                |

## 6. Directions that were still missing

These gaps set the plan of this study.

1. **One rule text for both backends.** Both studies compared a checker with a separate monitor. Neither ran one contract in both ([05](05-specification-language-design.md), [06](06-static-verification-backend.md), [07](07-runtime-verification-backend.md)).
2. **An oracle that does not depend on contracts.** Tracing simulators, output comparison and a card ([13](13-validation-and-benchmarking.md)).
3. **Properties that the sanitizer cannot build:** SFPU registers, replay slots, buffer and DST windows.
4. **Proofs instead of arguments** for consistency, convergence and the precision of marginals ([04](04-formal-foundations.md)).
5. **A statement for all interleavings and iteration counts**, where bounded models give only bounded results ([08](08-concurrent-protocol-verification.md)).
6. **Measured cost** of the monitor, enabled and disabled ([12](12-experimental-results.md)).
