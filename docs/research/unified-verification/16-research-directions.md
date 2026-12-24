# 16. Research directions

Question: **which open questions are worth more than engineering, and when should each be stopped?** None of these claims novelty. Section [09](09-related-work.md) names the closest work.

| #   | Topic                                                    | Closest work           | First result expected from        |
| --- | -------------------------------------------------------- | ---------------------- | --------------------------------- |
| R1  | Deriving contracts from code and traces                  | frame inference, Devil | footprints of all LLK functions   |
| R2  | Proving a contract against an ISA model                  | Sail, accfg            | one operation                     |
| R3  | Unbounded progress of real compute kernels               | synchronous dataflow   | balance of the corpus kernels     |
| R4  | Races of NoC pipelines from one trace, then symbolically | Scratch, TensorRace    | event graphs from the simulator   |
| R5  | Removing proved checks from the monitor                  | Clara                  | size of residual monitors         |
| R6  | Numerical contracts                                      | none searched          | list of defects with wrong values |

## R1. Deriving contracts

- **Question.** Which part of a contract can be computed from compiled code, and which part must a person write?
- **Hypothesis.** Footprints are computable for more than 90% of LLK functions. Requirements are not, but conflicting footprints propose them.
- **Limitation today.** Works for SFPU constants and replay slots. The owner had to be refined with template arguments by hand, because the code does not show which init an execute expects.
- **Method.** Read and write sets of all functions from IR and traces, over all template instances of the corpus. Compare the proposed conflicts with the labelled kernels.
- **Guarantee.** Over-approximated writes prove non-interference (Theorem 15). Under-approximated reads prove nothing.
- **Challenge.** Reads are implicit: `ELWADD` reads formats, counters and address modes that the instruction word does not name.
- **Success.** All register cases found without a written contract. **Stop** if a table of implicit reads becomes as large as the contracts themselves.

## R2. Contract against ISA

- **Question.** Can one LLK contract be proved from the instruction semantics?
- **Hypothesis.** For configuration and mode state yes, since the relevant instructions are few. For data no.
- **Method.** Model `SETC16`, `WRCFG`, `RMWCIB`, `REPLAY`, `MOP` and `SFPCONFIG`. Prove that `eltwise_binary_init` establishes what `eltwise_binary` reads. Compare with the traces.
- **Guarantee.** The contract is right with respect to the ISA documentation, which is itself marked as not contractual in places.
- **Success.** One operation proved, and a seeded wrong contract refuted. **Stop** if the model needs stall timing.

## R3. Unbounded progress

- **Question.** For how many real kernels does Theorem C3 apply after LLVM has optimized them?
- **Hypothesis.** For most, since the three threads come from one source with the same loops.
- **Method.** Extract gives and takes of each loop body per thread, compare the counters symbolically, list the reasons for failures. Seed leaks of one credit.
- **Guarantee.** No deadlock inside the kernel for any number of tiles, under H1 to H3.
- **Challenge.** Matching loops across three separately optimized programs. Row pages against tile pages.
- **Success.** At least half of the corpus kernels proved balanced, all seeded leaks found. **Stop** below a fifth.

## R4. Races across the NoC

- **Question.** Can one recorded run show races of other schedules in production data-movement kernels?
- **Hypothesis.** Yes, for kernels with single-owner counters. The event graph is linear in the trace.
- **Method.** Record gives, waits, NoC issues and barriers in the simulator. Check (H2) on each trace. Seed a missing barrier. Then replace the trace by occurrence counts, as TensorRace does for GPU kernels.
- **Guarantee.** All interleavings of the recorded trace. Nothing about other inputs.
- **Challenge.** Memory order of L1 and NoC is not documented well enough. Equality waits need an invariant.
- **Success.** Seeded races found on schedules where the output was right. **Stop** if most traces violate (H2).

## R5. Residual monitors

- **Question.** How much of the monitor remains when proved checks are removed?
- **Hypothesis.** 115 of 489 TTNN contexts need no monitor at all, and the rest less than half of the checks.
- **Method.** Pass the set of proved sites to the kernel build. Measure `.text`, time and the number of programs that fit into the kernel buffer.
- **Guarantee.** Reports at the same places (Theorem 5), if both sides saw the same program.
- **Challenge.** Static side and kernel build are two compilers. Sites need stable names.
- **Success.** Monitor smaller than the sanitizer on every thread. **Stop** if the saving is below a quarter.

## R6. Numerical contracts

- **Question.** Which wrong results come from valid protocols, for example reduce with a wrong scaler or precision lost by a format change?
- **Hypothesis.** A small set of value classes per DST tile (format, range, scale) finds the common cases.
- **Method.** Collect numerical defects from the issue trackers. Classify which would need a value domain.
- **Challenge.** Ground truth: a wrong tolerance looks like a defect.
- **Success.** Ten real defects expressed as one domain. **Stop** if each needs its own rule.

## Not recommended now

General SMT-based path exploration, model checking of whole programs, synthesis of transformers, and a proof assistant for the solver. No defect observed in this project needs them. A mechanized proof of Theorems 2 and 3 would be useful once the rules are stable.

## What could be a contribution

Stated as candidates that need a systematic literature search first:

1. One rule text that runs as a device monitor and as an abstract interpreter over the same compiled kernel, with per-instance refinement from decoded instructions.
2. Evidence that contract errors, not solver errors, are what agreement between two such tools hides, with counterexamples from production libraries.
3. A linear decision for deadlock and races over all interleavings of a trace, for hardware whose counters have one owner.
