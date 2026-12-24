# 6. Static verification backend

Question: **how does the prototype derive a static verifier from the shared contracts, what does it guarantee, and what should be kept from the current linter?**

## 6.1 Pipeline

```mermaid
flowchart LR
    LOG["JIT log<br/>exact GCC command"] --> TR["Translation<br/>(existing linter code)"]
    TR --> CL["Clang<br/>same TU, contract headers"]
    CL --> IR["LLVM IR, fully inlined<br/>hooks are marker calls"]
    IR --> FP["Footprints<br/>decoded instruction words"]
    IR --> EV["Events with SSA arguments"]
    FP --> REF["Contracts refined<br/>per instance"]
    EV --> SOL["Partitioned fixpoint<br/>rules on abstract values"]
    REF --> SOL
    SOL --> OUT["Verdict per site<br/>clause, slot, path, call stack"]
```

| Component   | Input                                       | Output                                          | Guarantee                                                      | Fails how                        |
| ----------- | ------------------------------------------- | ----------------------------------------------- | -------------------------------------------------------------- | -------------------------------- |
| Translation | logged SFPI command                         | Clang command for the same translation unit     | original command untouched, unknown flags rejected             | error with the flag              |
| Lowering    | contract headers instead of the sanitizer's | one marker call per hook, typed fields          | conversion to the field type happens in C++, as in the monitor | build error, never a silent skip |
| Footprint   | inlined IR                                  | writes to configuration, replay, SFPU constants | decodes instruction constants and stores                       | `unresolved` entry               |
| Refinement  | declared contract and footprint             | contract of this instance, list of gaps         | an undecodable function keeps its declared contract            | gap is reported                  |
| Solver      | events, control flow                        | partitions per block                            | Theorem 3 of [04](04-formal-foundations.md)                    | undecided                        |

The analyzed unit is one JIT context: architecture, kernel, variant and thread. Contexts are independent and can run in parallel.

## 6.2 Why LLVM IR instead of the Clang CFG

The current linter works on the Clang AST and CFG. The prototype works on optimized, inlined IR. This is the largest architectural difference, and each reason is a defect class that was observed.

| Subject                          | Clang CFG today            | Inlined IR                                                           |
| -------------------------------- | -------------------------- | -------------------------------------------------------------------- |
| Direct LLK calls, helper headers | need an entry per function | hooks are inside the LLK function, so the path to it does not matter |
| Template arguments, callbacks    | need call resolution       | resolved by the compiler                                             |
| Destructors, RAII                | not lowered in one probe   | ordinary code                                                        |
| Constants, equal conditions      | lost                       | folded, or equal SSA values                                          |
| Register footprints              | impossible                 | visible as instruction constants                                     |
| Source locations                 | exact                      | debug information, with inline stacks                                |
| Fidelity to the GCC program      | same frontend question     | the same, plus the optimizer's freedom                               |

Cost: nearly all time is spent in the Clang frontend. The median context needs 1.03 s for parsing, 0.03 s for inlining and optimization and **0.0009 s for the solver** (489 WH contexts, fenced clock, 12 jobs in parallel). See [12](12-experimental-results.md) for the comparison with the current linter.

**Recommendation \[R\]:** keep the linter's log parser, translator, dialect handling, target policy and diagnostics. Replace the event extraction. The GEN/KEEP solver remains useful for properties that Theorem 13 classifies as exact on marginals, but running two solvers is not worth the maintenance until a measured performance problem exists.

## 6.3 Abstract state

A partition is a pair of a property state and path facts.

- **Property state:** one abstract value per slot. Slots are operation seat, liveness, teardown duty, operand and snapshot fields, records of operation fields, windows and shared registers. Values are unset, a constant, a symbol, "at least $`n`$", unknown.
- **Path facts:** constants known for SSA values, and outcomes of comparisons.

Partitions with equal property state are merged and keep the facts they share. This is property simulation in the sense of ESP. More than 64 partitions at a point are joined into one, which then stays joined. One of 489 contexts reaches this limit, and raising it to 256 changes no verdict. After 16 further weakenings, falling lower bounds are widened to unknown.

Three refinements were added because real kernels needed them. Each is an instance of a general rule, not a pattern for one kernel.

| Refinement                                                | Kernel that needed it                                |
| --------------------------------------------------------- | ---------------------------------------------------- |
| Split at a `select` whose condition is undecided          | wait count chosen by a flag                          |
| Split on an instance index masked to at most two bits     | buffers alternating with the loop counter (bilinear) |
| Loads from constant tables take one of the table's values | compile-time argument arrays                         |

Comparisons between a loop counter and a bound use LLVM's ScalarEvolution, restricted to values that dominate the site (Lemma 3).

## 6.4 Verdicts

| Verdict                    | Meaning                                           | May be reported as                       |
| -------------------------- | ------------------------------------------------- | ---------------------------------------- |
| satisfied                  | all partitions satisfy the requirement            | holds for every run, under T, A, E, R, K |
| violated on all states     | every partition that reaches the site violates it | wrong if reached                         |
| violated on some states    | some partition violates it                        | possible, the path may be infeasible     |
| violated in last iteration | a loop bound proves it for the final iteration    | wrong if the loop runs to its end        |
| undecided                  | some value is unknown                             | open, with the reason                    |

An unknown call is havoc: every unit, window and register becomes unknown. A write that no hook reports can be treated the same way (`--distrust-unreported`). That is the sound choice for assumption (V) and leaves 5 instead of 115 contexts fully decided, because the library has many writes without a hook. The default lists them instead. **This is the largest gap between the theorem and the tool.**

## 6.5 Drift detection

For every inlined function with a contract, the footprint found in the IR is compared with the declared one.

- Registers loaded or read but not declared are a **gap**: the contract is wrong. It found that `exp_tile<true, false, None>` loads other registers than the derived contract said.
- Registers declared but not touched by this instance are removed for this context. This makes the static verdict more precise than the monitor, which must use the union over all template instances.
- Accesses are tracked for three constants and 32 single replay slots. The monitor groups the slots by eight.

The refinement distinguishes what an instance **certainly** does from what it **possibly** does. A load that dominates every exit sets the owner. A load on some paths, or one that covers part of a cell, makes the owner unknown. A use on some paths can lead to "undecided" but never to a definite report. A frame with an undecodable word or a call that was not inlined keeps its declared contract as possible only. Recorded instructions are charged to the function that replays them.

The review showed why each of these cases matters: every one had been a wrong "satisfied" before (U5 to U9 in [12](12-experimental-results.md)).

## 6.6 Soundness defects found in the implementation

The theory came first, and the implementation still violated it several times. Reviews searched for counterexamples by running the solver and the monitor on the same kernels, and by comparing both with a register model and the library source. Twelve defects were found and fixed: four in the solver, five in the refinement, three in the contracts. The counterexamples are kept as regression inputs, and the list is in [12](12-experimental-results.md).

The lesson \[R\]: directed counterexamples belong into continuous integration. Agreement on production kernels did not reveal a single one of these defects, and 26,000 randomly generated kernels did not either.

## 6.7 Limits

- One thread at a time. Balance between threads and kernels is the subject of [08](08-concurrent-protocol-verification.md).
- Recursion and unresolved calls are havoc.
- Products of two loaded table values are not tracked, which leaves one known false "possible" violation.
- Tiles that `pack_tile` writes one after another are not counted: a reserve for one tile followed by two packs is not reported.
- Tilize and untilize check only the first page, because the page unit of the buffer is chosen by the host.
- Functions without a window contract are listed by `attach.py`, and their buffer accesses are not checked.
- The scale of an exponential init is not compared with the scale flag of the execute, since they are not the same template argument.
- Values read from device registers or run-time arguments stay unknown. They cause most undecided checks.
- Clang and SFPI GCC may order or fold code differently. Trace comparison found no difference on the corpus, which is evidence and not a proof.
