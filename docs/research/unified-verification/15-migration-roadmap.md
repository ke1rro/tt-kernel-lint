# 15. Migration roadmap

Question: **in which order can the results be moved into production, and what must be true before each step?** All effort classes are estimates: S is days, M is weeks, L is months for one developer.

## 15.1 Steps and gates

```mermaid
flowchart TD
    M0["M0 Fix the current linter<br/>known defects"] --> M1["M1 IR events next to the CFG<br/>published hooks"]
    M1 --> M2["M2 New clauses<br/>windows, registers"]
    M1 --> M3["M3 Hook repairs upstream"]
    M2 --> M4["M4 Shared rules in TT-LLK<br/>monitor next to sanitizer"]
    M3 --> M4
    M4 --> M5["M5 Monitor is the default"]
    M5 --> M6["M6 Sanitizer retired"]
    M2 --> M7["M7 Balance between threads"]
    M2 --> M8["M8 Footprint ownership per bit"]
```

| Step | Content                                                                                     | Effort | Gate to enter                          | Gate to leave                                                                                                    |
| ---- | ------------------------------------------------------------------------------------------- | ------ | -------------------------------------- | ---------------------------------------------------------------------------------------------------------------- |
| M0   | direct LLK inits, reduction teardown, destructors: report as incomplete instead of guessing | S to M | none                                   | the false alarms of [00](00-prior-research-synthesis.md) are gone or marked incomplete, no seeded violation lost |
| M1   | second backend behind a flag, contracts from the published hooks, WH only                   | M      | maintainers accept the LLVM dependency | corpus runs without new failures, every difference to the CFG backend is explained                               |
| M2   | windows and SFPU ownership from the overlay, BH profile                                     | M      | M1                                     | labelled kernels pass, no violated-on-all-states finding on a kernel that is known to be right                   |
| M3   | the four hook repairs as pull requests with their failing kernels                           | S      | none                                   | accepted or rejected with a reason                                                                               |
| M4   | rules and monitor in TT-LLK, opt-in                                                         | L      | M2, M3, consent of TT-LLK              | P1 to P12 on both architectures, disabled build byte-identical                                                   |
| M5   | monitor by default in debug runs, sanitizer still available                                 | M      | cost not above the sanitizer's         | one release in CI without an unexplained difference, one run on WH silicon                                       |
| M6   | remove the sanitizer's comparison code, keep its hook interface                             | S      | M5                                     | maintainers' decision                                                                                            |
| M7   | one balanced iteration per compute kernel                                                   | M to L | M2                                     | seeded imbalance found, no false alarm on the corpus                                                             |
| M8   | register map with one owner per bit field                                                   | M      | M2                                     | every write of the corpus has an owner or is listed                                                              |

**M0 and M3 are worth doing even if everything else is rejected.**

## 15.2 Smallest useful production version

M1 plus the window rules of M2, Wormhole only, no change in TT-LLK. It finds stale init, stale configuration, missing waits, wrong counts and DST misuse, also in kernels that call LLK directly. It needs the overlay, the marker headers and the solver, together about 3,000 lines in the prototype.

It does not need the monitor, the SFPU contracts or any agreement with other teams.

## 15.3 What happens to the YAML

1. M1: the YAML stays. Both backends run, and differences are collected.
2. M2: entries whose effects the hooks describe are marked as covered. The CFG backend may skip them.
3. After M4: the YAML holds the list of API names per architecture and the texts of diagnostics. Effects are gone.

## 15.4 Stop conditions

| Observation                                                                     | Decision                                                             |
| ------------------------------------------------------------------------------- | -------------------------------------------------------------------- |
| M1 finds nothing that the CFG backend misses on real kernels within one quarter | stop, keep M0                                                        |
| More than one false violated-on-all-states finding per 500 contexts after M2    | stop adding clauses, fix contracts first                             |
| Monitor stays larger than the sanitizer after splitting by clause               | keep the sanitizer at run time, use shared contracts statically only |
| TT-LLK declines contracts                                                       | stay at M2 with the overlay                                          |

## 15.5 Order of work

By value against cost: M3, M0, M1, windows of M2, registers of M2, M8, M7, M4. The order of the last three depends on what the maintainers need. **M7 is the first step that finds a class of defects no existing tool finds before it hangs.**
