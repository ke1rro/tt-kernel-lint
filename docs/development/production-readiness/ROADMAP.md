# Roadmap

Goal: turn the LLVM IR backend of the [research prototype](../../research/unified-verification/README.md) into a static checker in `tt_kernel_lint/` that never shows an unqualified "clean" when a relevant effect was not analyzed.

## Decisions

| Decision                   | Choice                                                                     | Reason                                                                                              |
| -------------------------- | -------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------- |
| Integration                | own library `tt_kernel_lint_contract`, one program `tt-kernel-lint`        | the old engine was removed after parity was shown, see [LEGACY_RETIREMENT.md](LEGACY_RETIREMENT.md) |
| Reuse                      | log parsing, SFPI translation, frontend, target profiles                   | mature, tested, and shared by both backends                                                         |
| Attaching contracts        | in process, from data files, on the TT-Metal tree that the JIT log names   | removes `attach.py`, the overlays on disk and all fixed paths                                       |
| Unreported hardware writes | invalidate exactly the slots whose stating functions program the same bits | the corpus has few kinds of such writes; treating all as unknown left 5 of 489 contexts proved      |
| Missing coverage           | part of the verdict and of the exit status                                 | a clean exit must not hide unanalyzed effects                                                       |
| Runtime monitor, sanitizer | not part of this release                                                   | scope; the shared rules keep the path open                                                          |

## Milestones

| #   | Milestone                                                              | Depends on | Accept when                                                                                     | State                              |
| --- | ---------------------------------------------------------------------- | ---------- | ----------------------------------------------------------------------------------------------- | ---------------------------------- |
| M0  | reproducible baseline: tests, portable corpus, environment script, CI  |            | host workflow runs from a fresh clone without `/home/user/ttkl-env`                             | done, CI is deferred by the user   |
| M1  | engine in the production tree, in-process attachment, CLI              |            | same verdicts as the prototype on 489 + 483 TTNN contexts, or every difference explained        | done                               |
| M2  | soundness: audit, reference interpreter, regression tests              | M1         | U1 to U12 and all new defects covered by tests; fuzzing finds no wrong satisfied verdict        | done, repeated with every campaign |
| M3  | trustworthy coverage: complete instruction table, precise invalidation | M1         | no effect is dropped silently; strict handling is the default                                   | done                               |
| M4  | contracts: PACK reduce mask, further families, both architectures      | M3         | each has evidence, positive and negative tests; at least one family added without engine change | done, open functions in V3         |
| M5  | validation: corpora, mutations, simulators, card                       | M1 to M4   | confusion matrices on labelled sets, every difference explained                                 | done                               |
| M6  | diagnostics, developer documentation, performance                      | M5         | acceptance gates of the assignment, section 22, except fuzzing                                  | done                               |
| M7  | fuzzing and adversarial validation, then the release candidate         | M1 to M6   | gate below                                                                                      | done, first criterion open (K17)   |

## Fuzzing gate (M7)

Fuzzing is a permanent part of the tests and an additional gate. It does not change the order of M0 to M6. Task A1 already builds its foundation, the independent interpreter and the program generator.

| Step | Content                                                                                                                       | Starts when                    |
| ---- | ----------------------------------------------------------------------------------------------------------------------------- | ------------------------------ |
| F1   | reference interpreter, IR generator, differential check against the solver, shrinking                                         | now, as task A1                |
| F2   | algebraic properties of the abstract domain, bounded exhaustive programs, partition limits                                    | the solver interface is stable |
| F3   | coverage-guided targets for the word decoder, the hook decoder, the capture and the contract file readers (libFuzzer)         | M3 is merged                   |
| F4   | kernels from a grammar on real LLK interfaces, metamorphic changes, mutations of corpus kernels with classified results       | M4 is merged                   |
| F5   | builds with AddressSanitizer, UndefinedBehaviorSanitizer and LeakSanitizer, programs that stress time and memory              | M4 is merged                   |
| F6   | full campaign on the integrated tool, fixes with regression tests, repeated campaign, `FUZZING_AND_ADVERSARIAL_VALIDATION.md` | M6 is done                     |

Budgets and acceptance criteria are written down before F6 starts. An unresolved confirmed soundness defect in the supported scope blocks the release. A timeout or an exhausted budget must never look like a successful verification. Only minimized cases run on the simulators, and only cases that are known to be safe run on the card. CI gets a short campaign with fixed seeds.

## Deferred

Runtime monitor in production, residual monitoring, deadlock and balance across threads, Quasar, SMT, an external specification language.
