# 10. Architectural alternatives

Question: **which architecture should the project adopt, and what evidence separates the candidates?**

## 10.1 Candidates

| Name                      | Source of truth                       | Static side                              | Runtime side                |
| ------------------------- | ------------------------------------- | ---------------------------------------- | --------------------------- |
| **S0** Status quo         | two: `api_spec.yaml`, sanitizer hooks | Clang CFG, GEN/KEEP                      | LLK Sanitizer               |
| **S1** Adapter            | sanitizer hooks                       | IR events from the hooks, own rules      | LLK Sanitizer, unchanged    |
| **S2** Shared contracts   | hooks and one rule text in C++        | IR events, rules on abstract values      | the same rules on L1 values |
| **S3** Generated engines  | an external DSL or data file          | generated                                | generated                   |
| **S4** ISA-level verifier | a formal ISA model                    | symbolic execution of the Tensix streams | none                        |

S2 is what the prototype implements. Its mode *as published* is S1.

```mermaid
flowchart LR
    subgraph S0
        Y0["YAML"] --> A0["static"]
        H0["hooks"] --> B0["sanitizer"]
    end
    subgraph S1
        H1["hooks"] --> A1["static rules"]
        H1 --> B1["sanitizer rules"]
    end
    subgraph S2
        H2["hooks and contracts"] --> R2["one rule text"]
        R2 --> A2["abstract values"]
        R2 --> B2["L1 values"]
    end
    subgraph S3
        D3["external DSL"] --> G3["generator"]
        G3 --> A3["static engine"]
        G3 --> B3["runtime engine"]
    end
```

## 10.2 Decision matrix

**Bold** entries were measured here. All others are estimates.

| Criterion                        | S0                                | S1                           | S2                                                             | S3                               | S4                         |
| -------------------------------- | --------------------------------- | ---------------------------- | -------------------------------------------------------------- | -------------------------------- | -------------------------- |
| Expressiveness                   | modes, flat snapshots             | sanitizer clauses            | **plus windows, registers, teardown, assertions**              | as far as the DSL goes           | everything the ISA defines |
| Same meaning on both sides       | no, **six documented deviations** | tested, two rule texts       | **by construction, 0 disagreements in random tests**           | depends on the generator         | not applicable             |
| Soundness condition              | hidden assumptions                | as S2                        | explicit, assumptions T to K of [04](04-formal-foundations.md) | plus a correct generator         | plus a correct ISA model   |
| Seeded lifecycle violations (24) | **14 found, 19 false alarms**     | not measured on this set     | **24 found**                                                   |                                  |                            |
| Kernels with SFPU operations     | static only                       | **sanitizer does not build** | **both sides**                                                 | possible                         | possible                   |
| Static cost per context          | **0.8 s**                         | as S2                        | **1.1 s, solver under 1 ms**                                   | as S2                            | far higher                 |
| Runtime `.text` relative to off  | **3.1 to 6.6**                    | **3.1 to 6.6**               | **3.9 to 11.5**                                                | unknown                          | none                       |
| Cost when disabled               | **0 bytes**                       | 0 bytes                      | **0 bytes**                                                    | 0 bytes if done the same way     | none                       |
| New operation                    | YAML entry and hook               | hook                         | hook                                                           | hook and DSL entry               | ISA model unaffected       |
| New rule family                  | two engines                       | two rule texts               | **one rule, window family: 5 rules in 40 lines**               | DSL, two generators              | derived property           |
| New components to maintain       | none                              | event extraction             | event extraction, monitor                                      | language, parser, two generators | simulator-grade model      |
| Changes in TT-LLK                | none                              | none                         | replacement of `sanitizer/api.h`, new hooks                    | hooks or an external binding     | none                       |
| Migration risk                   | none                              | low                          | medium                                                         | high                             | very high                  |
| Research contribution            | low                               | low                          | medium                                                         | medium                           | high, uncertain            |

## 10.3 Decision

**S2, introduced through S1 [R].**

- **Against S0.** The two sources already disagree, and neither covers what the other misses.
- **Against staying at S1.** It keeps two rule texts and cannot add a rule family without writing it twice. It is still the right first step, because it changes nothing in TT-LLK and delivers value at once.
- **Against S3.** An external language solves a problem that did not occur: every rule fits in a few branch-free lines of C++. It adds a parser, two generators and a binding between names and C++ templates, which is where the YAML drifted. **Reconsider if a third consumer appears**, for example a generator of documentation.
- **Against S4.** No complete formal ISA model exists, and the vendor's documentation marks behaviour as not contractual. Its idea survives in a small form: footprints compare contracts with decoded instructions.

## 10.4 What would change the decision

| Observation                                                 | Consequence                                                                          |
| ----------------------------------------------------------- | ------------------------------------------------------------------------------------ |
| The monitor cannot be brought to the sanitizer's size       | keep S1 at run time, S2 for the static side only                                     |
| TT-LLK maintainers do not accept contracts in their headers | keep the overlay, accept drift checks as a permanent cost                            |
| A rule needs a branch on values                             | Theorem 2 no longer covers it, prove it separately or move it out of the shared text |
| Clang can no longer compile kernels that SFPI GCC accepts   | lower with GCC plugins or analyze the ELF                                            |

## 10.5 Combinations of analyses

The remaining choice is how many engines the static side needs.

| Property                          | Method                                                                | Why                                                         |
| --------------------------------- | --------------------------------------------------------------------- | ----------------------------------------------------------- |
| Seat, fields, snapshots, teardown | partitioned states                                                    | snapshots compare two variables, so marginals are not exact |
| Windows of one thread             | the same, with loop facts from LLVM                                   | counts and indices are SSA values                           |
| Register ownership                | the same, with footprints                                             | needs the per-instance view                                 |
| Balance between threads           | one balanced iteration ([08](08-concurrent-protocol-verification.md)) | a relation between three programs                           |
| Races across the NoC              | event graph of a trace                                                | exact for the trace, linear                                 |

One engine covers the first three rows. No property here justified an SMT solver, a model checker or a general relational domain.
