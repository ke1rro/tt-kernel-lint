# 13. Validation and benchmarking

Question: **how can the framework be tested without letting the contracts confirm themselves?**

## 13.1 The problem

The static backend and the monitor share rules and contracts. Their agreement shows that both are implemented consistently, and nothing about the hardware. Three defects of this prototype illustrate the danger. In each, both backends agreed and both were wrong.

| Defect | Shared mistake                                                                | What revealed it                                        |
| ------ | ----------------------------------------------------------------------------- | ------------------------------------------------------- |
| U10    | an init in fast mode counted as the owner of the constants for the exact mode | reading the library, then output on simulators and card |
| U11    | block operations checked only their first tile                                | reading the library                                     |
| DST    | the hook sat in a wrapper that some library functions bypass                  | false alarms on kernels known to be right               |

## 13.2 Sources of truth

| Source                                   | Independent of the contracts?        | Used for                           | Weakness                                         |
| ---------------------------------------- | ------------------------------------ | ---------------------------------- | ------------------------------------------------ |
| Output on the card                       | **yes**                              | register cases, PACK format defect | Blackhole only                                   |
| Output, abort or hang on ttsim           | yes, but it is a vendor model        | all labelled kernels               | omits `SFPLOADMACRO`, not cycle accurate         |
| Register and instruction traces          | yes                                  | footprints, hook audit             | what was not executed is not seen                |
| Comparison with a freshly configured run | yes                                  | false reports of the sanitizer     | needs a list of fields that no instruction reads |
| Labels by hand                           | **partly**, same author as the rules | lifecycle and window kernels       | small mutations of one kernel                    |
| Upstream sanitizer                       | yes for the rules, no for the hooks  | host parity, corpus comparison     | has errors of its own                            |
| Monitor against static backend           | **no**                               | solver and lowering                | blind for contract errors                        |

**Rule \[R\]:** a contract is validated only by one of the first four rows.

## 13.3 Levels of testing

```mermaid
flowchart BT
    A["Rules and domains<br/>random traces, exact oracle"] --> B["Solver<br/>small kernels with control flow"]
    B --> C["Contracts<br/>conformance kernels with output"]
    C --> D["Corpus<br/>regression of verdicts, triage"]
    D --> E["Shadow run in CI<br/>unexplained differences"]
```

| Level | Finds                                          | Cannot find                          | Reproduction                                             |
| ----- | ---------------------------------------------- | ------------------------------------ | -------------------------------------------------------- |
| A     | unsound operators, difference to the sanitizer | loops, symbols, facts, registers     | `tests/run_host_checks.sh`                               |
| B     | unsound solver steps                           | wrong contracts                      | `tests/solver_regressions.py`, `results/R-checks/r_*.py` |
| C     | wrong or missing contracts                     | operations without a kernel          | `run_cases.sh`, `device/run_campaigns.sh`                |
| D     | crashes, unexpected changes, false alarms      | misses, since the truth is not known | `corpus_eval.py`, `corpus_compare.py`                    |
| E     | rare combinations                              |                                      | proposed                                                 |

The defects U1 to U9 were invisible to levels A, C and D. **Level B with directed counterexamples was necessary.** Random kernels at level B (26,000) also missed U1 to U4, so a generator does not replace directed cases.

## 13.4 Classes of findings

| Class                   | Criterion                                                            | Example here                                                                         |
| ----------------------- | -------------------------------------------------------------------- | ------------------------------------------------------------------------------------ |
| Hardware failure        | abort, hang or corrupted state on a device                           | missing `tile_regs_release`, replay of overwritten slots                             |
| Numerical failure       | wrong output, the run completes                                      | PACK format not restored, overwritten SFPU constants                                 |
| Protocol violation      | a right is used that was not acquired, output may be right by timing | missing `cb_wait_front`                                                              |
| Sanitizer-only mismatch | reported although the registers equal a fresh configuration          | transpose with `acc_to_dest`                                                         |
| API policy              | documented order violated, no effect on state found                  | missing MATH part of `reduce_uninit`                                                 |
| Potential violation     | static, some states only                                             | condition on a product of table values                                               |
| Unsupported             | operation without contract                                           | `unsupported()` hooks                                                                |
| Incomplete              | value unknown to the analysis                                        | operand format from a run-time argument                                              |
| Unresolved              | evidence conflicts or is missing                                     | `SizeSel=2` write in the WH packer reconfiguration ([02](02-llk-sanitizer-audit.md)) |

A finding keeps its clause, so it can be assigned to a class by rule. The class "hardware failure" is only used if a device or simulator showed it.

## 13.5 Metrics

| Metric                | Definition                                                                                                           |
| --------------------- | -------------------------------------------------------------------------------------------------------------------- |
| True positive         | the thread or run is wrong and the tool reports a violation in it                                                    |
| False negative        | wrong, and no violation is reported. **Undecided counts as a miss**, and so does a kernel that the tool cannot build |
| False positive        | right, and a violation is reported                                                                                   |
| Undecided             | counted separately on right threads, never as an alarm                                                               |
| Precision, recall, F1 | only on labelled sets. On the corpus the truth is not known, so none is given                                        |
| Coverage              | contexts analyzed, contexts with every check decided, functions with a contract                                      |

The unit is one thread of one kernel. A thread counts as found if any violation is reported in it, so the metric does not require the right clause. The register cases also compare the slot by hand.

## 13.6 Hold-out

Rules and solver were designed on the example kernel and its mutations. The following sets were not used for the design. Findings in them did lead to fixes, so the final numbers are not hold-out numbers.

| Set                                                         | Role                     | Result                                          |
| ----------------------------------------------------------- | ------------------------ | ----------------------------------------------- |
| Register cases for `rand`, `matmul`, `relu_max`, `negative` | false and missed reports | all right, see [12](12-experimental-results.md) |
| Kernels for the whole compute API (`api_kernels.py`)        | false alarms             | no static violation                             |
| LLK gtests on both chips                                    | robustness, false alarms | triaged by class                                |
| Counterexamples by the reviewer                             | soundness                | 12 defects, fixed                               |

This is weaker than a real hold-out. The same author wrote contracts and most labels, and the TTNN corpus was used to find missing precision. **Before a recommendation to replace anything, someone else must label kernel families that were never analyzed.**

## 13.7 Benchmark procedure

- **Static cost:** the same contexts, same machine, same number of parallel jobs, tools interleaved. Every clock read is enclosed by sequentially consistent fences. Peak memory from `wait4`.
- **Runtime cost:** `.text` of the same kernel variant in four builds, matched by content. Time as simulated clock from kernel entry to exit.
- **Disabled cost:** byte comparison of all loaded sections against headers without hooks.
- **Compile cost:** interleaved, five repetitions, one process at a time.
- A result is reported with its number of samples and with what was excluded.

Not measured: time on the card, energy, solver behaviour beyond the corpus.
