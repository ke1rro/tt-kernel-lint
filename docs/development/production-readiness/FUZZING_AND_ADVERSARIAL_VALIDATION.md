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

## Solver campaign

To be written with the results of task A1.
