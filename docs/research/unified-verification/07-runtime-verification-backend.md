# 7. Runtime verification backend

Question: **should the runtime side adapt the existing sanitizer, share contracts with it, or be generated? What does it cost, and when may the sanitizer be retired?**

## 7.1 Alternatives

| Alternative                           | What it is                                                                                                      | Built here          | Advantage                                               | Disadvantage                                                           |
| ------------------------------------- | --------------------------------------------------------------------------------------------------------------- | ------------------- | ------------------------------------------------------- | ---------------------------------------------------------------------- |
| **A.** Compatibility adapter          | the sanitizer stays, its hooks also feed the static backend                                                     | yes, "as published" | no change in TT-LLK                                     | inherits its four false-positive patterns and its gaps                 |
| **B.** Shared contract infrastructure | hooks and rules are shared, the monitor replaces the sanitizer's comparison code behind the same hook interface | yes                 | one meaning for both sides, extensible, hooks unchanged | the monitor must reach the sanitizer's maturity in reporting           |
| **C.** New generated engine           | monitor code generated from an external specification                                                           | no                  | free choice of representation                           | new hooks everywhere, a generator, a second source next to the library |

**Recommendation \[R\]: B, reached through A.** The experiment that decides against C: the drop-in header set of B compiles 612 of 612 contexts byte-identically when disabled, reproduces 384,000 random sanitizer steps, and needed no edit of a hook that was right.

## 7.2 Design

```mermaid
flowchart TD
    HOOK["SAN_HOOK(...)"] --> API["sanitizer/api.h<br/>replacement header"]
    API --> RULE["rules.hpp"]
    RULE --> MACH["Machine: values in L1<br/>known and unknown bits"]
    MACH --> LOG["Log of 12-byte records<br/>per thread"]
    MACH --> BOX["Mailbox word<br/>visible to a tracer"]
    LOG --> HOST["Host decoder<br/>unit, field, clause, values"]
    BOX --> HOST
```

- State fits in the 1024 bytes that the sanitizer already owns: one record per unit, a presence bit and an unknown bit per slot, 16-bit counts for windows, owners for seven register cells.
- A step has no branch that depends on the operation. It has the form load, compare, store.
- A report is three words. No device print is needed, so the monitor also works in kernels that use print themselves.
- Unknown and violated are counted separately, which settles requirement N4 of the audit.
- It always continues after a violation. Stopping at the first one, like the sanitizer's assert carrier, is not implemented. By Lemma 1 the first violation is the same under every policy.

## 7.3 Cost

Median over the same 50 Wormhole programs (49 kernels per thread) in four builds, on the simulator. The programs are those that the sanitizer can build, so kernels with SFPU operations are missing.

| `.text` in bytes | Off  | Device print only | Sanitizer | Monitor    |
| ---------------- | ---- | ----------------- | --------- | ---------- |
| UNPACK           | 1688 | 2812              | 10,472    | **19,428** |
| MATH             | 1096 | 1720              | 7,216     | 8,068      |
| PACK             | 2568 | 2568              | 8,028     | 10,008     |

| Kernel time relative to off | Sanitizer | Monitor  |
| --------------------------- | --------- | -------- |
| UNPACK                      | 4.45      | **5.37** |
| MATH                        | 5.01      | **5.40** |
| PACK                        | 3.56      | **4.30** |

**This is a negative result.** The prototype's monitor is larger and slower than the sanitizer. It also checks more: windows on every wait, use and pop, registers, and teardown. Two consequences were observed.

- Seven WH and two BH programs no longer fit into the 70,656-byte kernel configuration buffer.
- Compile and link time per kernel grows by a factor of 2.6 (median of 12 kernels, range 1.9 to 4.0). The sanitizer needs 4.4 [E-host].

**Disabled, the cost is zero.** With the contracts in all headers and the define absent, all loaded sections of 612 of 612 contexts are byte-identical to the original build, on both architectures. The contexts cover every kernel source and thread of the corpus.

Ways to reduce the cost, none of them measured:

| Option                                              | Basis                                                     |
| --------------------------------------------------- | --------------------------------------------------------- |
| Remove checks that the static side proved           | Theorem 5. In 115 of 489 contexts every check is proved   |
| Call one outlined step function instead of inlining | rules are branch-free and take few arguments              |
| Compile clause groups separately                    | a clause mask already exists, but only suppresses reports |
| Check windows once per block instead of per tile    | `Cover` exists for block operations                       |

## 7.4 Where the monitor is weaker than the static side

- It uses the union of register footprints over all template instances. This causes its four false alarms in 69 register runs.
- It sees only executed paths. Three contexts per chip of the TTNN corpus never ran.
- Counts have 16 bits, like the hardware tile counters. A wait for more than 65,535 items is therefore a precondition violation, and the monitor then reports falsely.
- A register load on some paths only counts as a load, because the contract is declared and not observed.
- It shares its rules and contracts with the static side. The three contract defects U10 to U12 were invisible to both.
- It cannot see a defect in a path that the simulator build leaves out ([03](03-hardware-semantic-model.md), 3.5).

Where it is stronger: run-time arguments, data-dependent loops and device registers, which cause most undecided static checks.

## 7.5 When the sanitizer may be retired

[R] Not now. Each condition has a test.

1. P1 to P12 of [02](02-llk-sanitizer-audit.md) are met on both architectures. Open: P8 on BH, P10 for the monitor's source locations.
2. The four repaired hook patterns are accepted by the TT-LLK maintainers. They change what is reported, so this is their decision.
3. The monitor builds and runs in every program in which the sanitizer does. Today it fails in some because of its size.
4. Its cost is not higher than the sanitizer's for the same clauses.
5. Both run side by side in continuous integration for one release without an unexplained difference.
6. A run on Wormhole silicon exists.

Until then the sanitizer stays, and nothing in this work requires removing any of its checks.
