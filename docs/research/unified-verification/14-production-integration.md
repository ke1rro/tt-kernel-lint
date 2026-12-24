# 14. Production integration

Question: **where does the code go, how is it built and tested without hardware, and which decisions are not ours to make?** Everything here is a recommendation [R] unless marked otherwise.

## 14.1 Repositories and ownership

```mermaid
flowchart LR
    subgraph LLKR["tt-metal, TT-LLK"]
        L1["hooks and contracts<br/>in LLK functions"]
        L2["shared rules and monitor<br/>sanitizer/"]
        L3["conformance kernels"]
    end
    subgraph LINT["tt-kernel-lint"]
        T1["log parsing, translation"]
        T2["IR events, solver"]
        T3["diagnostics, baseline"]
    end
    L1 --> L2
    L2 -- "same headers, pinned revision" --> T2
    T1 --> T2 --> T3
    L3 --> T2
    L3 --> L2
```

| Part                               | Home            | Owner                                   | Reason                            |
| ---------------------------------- | --------------- | --------------------------------------- | --------------------------------- |
| Hooks, contracts                   | TT-LLK headers  | LLK developers                          | change together with the function |
| Rules, windows, monitor            | TT-LLK `tools/` | LLK developers, tool maintainers review | both consumers compile this text  |
| Marker implementation of the hooks | tt-kernel-lint  | tool maintainers                        | the kernel build never sees it    |
| Solver, footprints, diagnostics    | tt-kernel-lint  | tool maintainers                        | needs LLVM                        |
| Conformance kernels                | TT-LLK tests    | shared                                  | run on simulator and card there   |

Until TT-LLK accepts contracts, tt-kernel-lint carries them as an overlay of edited header copies. The installed files are not modified. This is what the prototype does.

## 14.2 Build

| Topic          | Proposal                                                                                                                 | Evidence                                           |
| -------------- | ------------------------------------------------------------------------------------------------------------------------ | -------------------------------------------------- |
| New dependency | LLVM libraries besides Clang. Both come from the LLVM 20 packages that the linter already needs                          | the prototype links against the same packages      |
| Kernel builds  | unchanged when disabled                                                                                                  | 612 of 612 contexts byte-identical [E-host]        |
| Blackhole      | a second target profile for the translator, and the BH overlay                                                           | 483 TTNN and 3156 LLK contexts analyzed, 21 errors |
| Dialect        | one change in the linter's option table (`tt_kernel_lint/src/ttkl/sfpi_option_rules.hpp:11-13`) should be reviewed first | found while translating the corpus                 |

## 14.3 Continuous integration without hardware

| Job              | Content                                                                 | Time in the prototype              | Hardware  |
| ---------------- | ----------------------------------------------------------------------- | ---------------------------------- | --------- |
| Host checks      | rules, domains, parity with the sanitizer, solver against monitor       | 15 s                               | none      |
| Contract check   | overlay or headers compile, no gaps, list of functions without contract | seconds                            | none      |
| Labelled kernels | 81 kernels, every thread has a label                                    | under 1 minute with 32 jobs        | none      |
| Corpus           | fixed set of JIT contexts, changes of verdict against a stored result   | 37 s for 489 contexts with 20 jobs | none      |
| Simulator        | labelled kernels with the monitor                                       | minutes                            | simulator |
| Card             | register cases, because simulator builds leave instructions out         | minutes, nightly                   | card      |

The corpus needs JIT logs and generated files. They come from one simulator run per revision and can be cached. **They must not be committed**, since they hold machine paths and are large.

## 14.4 Versions

- A contract is valid for one library revision. Results name the revisions of TT-Metal, SFPI, simulator and contracts.
- The tool refuses unknown CPUs, flags and SFPI versions, as today.
- A new TT-Metal revision is accepted when contracts compile, no new gap appears, and the corpus difference has been read by a person.

## 14.5 Failing visibly

| Situation                                       | Required behaviour                                   | Prototype                                 |
| ----------------------------------------------- | ---------------------------------------------------- | ----------------------------------------- |
| Hook text changed upstream                      | error with the function name                         | yes                                       |
| No hook reached in a thread                     | error "no contract is attached"                      | yes                                       |
| Function without contract                       | unknown effect, listed                               | yes for `unsupported()`                   |
| Unreported write                                | listed, or unknown with an option                    | yes, off by default                       |
| Output that depends on memory addresses         | two runs give the same bytes                         | yes, fixed after a comparison of two runs |
| **Assertion macro replaced by another header**  | test that a false assertion is found in every thread | added after the review found it           |
| Library function that bypasses the hooked layer | hooks at the lowest layer that has the information   | done for DST sections                     |

The last two rows are defects of this prototype that stayed invisible, because a missing check looks like a clean result. **Every hook needs one kernel that violates it, in every thread.**

## 14.6 Decisions that need other maintainers

| Decision                                                             | Who                                                      |
| -------------------------------------------------------------------- | -------------------------------------------------------- |
| Contracts and window hooks in TT-LLK headers                         | TT-LLK                                                   |
| The four repaired hook patterns ([02](02-llk-sanitizer-audit.md))    | TT-LLK                                                   |
| Whether a missing `uninit` at kernel end is an error                 | TT-LLK, API owners                                       |
| Whether init and execute must agree in all shared template arguments | SFPU API owners                                          |
| Meaning of a reserve or wait on a buffer with row pages              | TT-Metal                                                 |
| Retiring `sanitizer/`                                                | TT-LLK, after the gates of [15](15-migration-roadmap.md) |

## 14.7 Risks

| Risk                                        | Signal                                           | Response                                            |
| ------------------------------------------- | ------------------------------------------------ | --------------------------------------------------- |
| Undecided checks make users ignore the tool | share of contexts with a decided verdict         | show violations first, count open checks per kernel |
| Overlay falls behind upstream               | `attach.py` stops                                | move contracts upstream, or pin                     |
| Clang diverges from SFPI GCC                | contexts that fail to compile, trace differences | keep the trace comparison in the corpus job         |
| Contract is wrong on both sides             | none from the tools                              | conformance kernels on card, footprints             |
| Monitor too large for a kernel              | build or launch fails                            | split by clause group, drop proved checks           |
