# Unified hardware protocol verification for Tenstorrent kernels

**Status: research in progress, 24 December 2026.** The prototype and most experiments are done. The independent review
has not been completed, and the numbered documents and `FORMAL_RESEARCH_REPORT.md` are not written. Treat the results
below as unreviewed.

The question is whether one set of contracts can serve both the static kernel checker and a runtime monitor that could
replace the LLK Sanitizer. The prototype states each rule once, in `prototypes/contract/include/ttc/rules.hpp`. The
static backend evaluates it over the LLVM IR of a kernel, and the monitor runs it on the device or simulator.

## Results so far

"Card" is a Blackhole p150b. "Simulator" is ttsim. No Wormhole silicon was available.

| Question                                                          | Result                                                                                                                                                                                                                            | Data                                                          |
| ----------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------- |
| Do the shared-register rules match what kernels do?               | The static verdict is right in 63 of 63 runs: 22 on each simulator and 19 on the card. The monitor is right in 59; its four errors are false alarms                                                                               | `results/P-registers/`                                        |
| Can static analysis find what the simulator cannot show?          | Yes, one case. `cumsum` followed by fast `exp` with a single init gives a wrong result on the card and a right one on both simulators, because simulator builds leave out the macro instructions that overwrite the replay buffer | `results/P-registers/card-join.json`                          |
| Does the static backend find what the upstream sanitizer reports? | Yes, all 19 reported fields in 11 programs, and the PACK reconfiguration defect in two more programs per chip. Those 11 programs are correct, and their reports disappear with the four repaired hooks                            | `results/P-compare-published.json`, `P-compare-repaired.json` |
| Do static verdicts agree with the monitor on real TTNN programs?  | Yes, in both directions, on 411 WH and 501 BH contexts. This checks the solver only, since both sides use the same rules                                                                                                          | `results/P-monitor-join.json`                                 |
| How much does the static backend decide?                          | Of the TTNN contexts, 115 of 489 (WH) and 104 of 483 (BH) are fully decided and clean, 25 and 31 have a reported violation, and 349 and 348 keep at least one undecided check                                                     | `results/P-corpus/`                                           |
| What does path sensitivity contribute?                            | Without it 46 contexts are clean instead of 115. Raising the limit above 16 partitions changes no count                                                                                                                           | `results/P-ablation.json`                                     |

Most undecided checks depend on device registers or runtime arguments. An undecided check is never reported as safe.

## Known limits

- Contracts for SFPU functions are the union over all template instances. The monitor uses that union, which causes its
  four false alarms. The static backend refines each contract to the instance it analyzes.
- "Violated on all states" means all states that reach the check in the analysis. The analysis can still consider a
  branch that never runs. A known example is a condition on the product of two table entries.
- Seven Wormhole and two Blackhole programs finish without the monitor but not with it. In all nine the larger kernels
  exceed the kernel configuration buffer.
- The clang-tidy check has not been run on the prototype.

## Layout

| Path                   | Content                                                                                                 |
| ---------------------- | ------------------------------------------------------------------------------------------------------- |
| `prototypes/contract/` | Rules, monitor, static backend, contract derivation, labelled kernels                                   |
| `prototypes/corpus/`   | Capture and replay of TT-Metal programs. Run `gunzip -k manifest.json.gz` before using the scripts      |
| `prototypes/simtrace/` | Tracing patch for ttsim and its analysis                                                                |
| `results/`             | Raw and derived data. The prefix names the track: `A` audit, `B` formal, `C` experiments, `P` prototype |
| `working/`             | Notes of the tracks. These are intermediate and not validated conclusions                               |

The scripts expect the pinned tools under `/home/user/ttkl-env`, and `evaluate.py` imports `docs/probe.py` from the
earlier research, which is not on this branch. They do not run from a fresh clone yet.

## Next

1. Finish the independent review of the solver and the contracts, and fix what it finds.
2. Measure the cost of the monitor against the upstream sanitizer.
3. Write the documents and the formal report.
