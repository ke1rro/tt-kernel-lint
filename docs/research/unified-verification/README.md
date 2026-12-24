# Unified hardware protocol verification for Tenstorrent kernels

**Read [FORMAL_RESEARCH_REPORT.md](FORMAL_RESEARCH_REPORT.md) first.** It is self-contained: results, definitions, proofs, experiments, decision and roadmap. The numbered documents give the detail.

**The question.** Can one set of contracts serve both the static kernel checker and a runtime monitor that could replace the LLK Sanitizer?

**The answer.** Yes for the contracts, not yet for the replacement. The prototype states each rule once. The static backend evaluates it over the LLVM IR of a kernel, and the monitor runs it on the device. The static side is ready to become a second backend of tt-kernel-lint. The monitor is larger and slower than the sanitizer and has not run on Wormhole silicon.

"Card" means a Blackhole p150b everywhere. **No Wormhole silicon was available.**

## Documents

| Document                                                         | Question                                                       |
| ---------------------------------------------------------------- | -------------------------------------------------------------- |
| [00 Prior research](00-prior-research-synthesis.md)              | What did the two earlier investigations establish?             |
| [01 Ecosystem](01-existing-verification-ecosystem.md)            | Which tools exist, and what does each cover?                   |
| [02 Sanitizer audit](02-llk-sanitizer-audit.md)                  | What does the LLK Sanitizer check, and how reliably?           |
| [03 Hardware model](03-hardware-semantic-model.md)               | Which hardware state must a contract describe?                 |
| [04 Formal foundations](04-formal-foundations.md)                | What does a verdict mean, and when is it true?                 |
| [05 Specification language](05-specification-language-design.md) | Where are the semantics written down?                          |
| [06 Static backend](06-static-verification-backend.md)           | How is the static verifier derived?                            |
| [07 Runtime backend](07-runtime-verification-backend.md)         | What does the monitor cost, and when may the sanitizer retire? |
| [08 Concurrency](08-concurrent-protocol-verification.md)         | What can be proved about threads that wait for each other?     |
| [09 Related work](09-related-work.md)                            | What is established already?                                   |
| [10 Alternatives](10-architectural-alternatives.md)              | Which architecture, and why?                                   |
| [11 Developer workflow](11-developer-workflow.md)                | What does a developer do?                                      |
| [12 Results](12-experimental-results.md)                         | What was found, missed and paid?                               |
| [13 Validation](13-validation-and-benchmarking.md)               | How can contracts be tested independently?                     |
| [14 Production integration](14-production-integration.md)        | Where does the code go?                                        |
| [15 Migration roadmap](15-migration-roadmap.md)                  | In which order, with which gates?                              |
| [16 Research directions](16-research-directions.md)              | What is worth more than engineering?                           |

## Data and code

| Path                   | Content                                                                                                               |
| ---------------------- | --------------------------------------------------------------------------------------------------------------------- |
| `prototypes/contract/` | Rules, monitor, static backend, contract derivation, labelled kernels                                                 |
| `prototypes/corpus/`   | Capture and replay of TT-Metal programs. Run `gunzip -k manifest.json.gz` before using the scripts                    |
| `prototypes/simtrace/` | Tracing patch for ttsim and its analysis                                                                              |
| `results/`             | Raw and derived data. The prefix names the origin: `A` audit, `B` formal, `C` experiments, `P` prototype, `R` review  |
| `working/`             | Notes of the research tracks and the review. **Intermediate**, superseded by the numbered documents where they differ |

The scripts expect the pinned tools under `/home/user/ttkl-env`. `evaluate.py`, `api_kernels.py` and `r_kernels.py` also import `docs/probe.py` from the earlier research, which is not on this branch. **They do not run from a fresh clone.** Section 18 of the report lists the commands.

No production code was changed. The prototype is separate from `tt_kernel_lint/`, and the vendored `tt-metal` is unmodified.
