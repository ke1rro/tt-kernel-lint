# Roadmap

Goal: turn the LLVM IR backend of the [research prototype](../../research/unified-verification/README.md) into a static checker in `tt_kernel_lint/` that never shows an unqualified "clean" when a relevant effect was not analyzed.

## Decisions

| Decision                   | Choice                                                                       | Reason                                                                                         |
| -------------------------- | ---------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------- |
| Integration                | second backend beside `tt-init-check`, own library `tt_kernel_lint_contract` | the old engine stays for differential tests until parity is shown                              |
| Reuse                      | log parsing, SFPI translation, frontend, target profiles                     | mature, tested, and shared by both backends                                                    |
| Attaching contracts        | in process, from data files, on the TT-Metal tree that the JIT log names     | removes `attach.py`, the overlays on disk and all fixed paths                                  |
| Unreported hardware writes | invalidate exactly the slots whose stating functions program the same bits   | the corpus has few kinds of such writes; treating all as unknown left 5 of 489 contexts proved |
| Missing coverage           | part of the verdict and of the exit status                                   | a clean exit must not hide unanalyzed effects                                                  |
| Runtime monitor, sanitizer | not part of this release                                                     | scope; the shared rules keep the path open                                                     |

## Milestones

| #   | Milestone                                                              | Depends on | Accept when                                                                                     | State   |
| --- | ---------------------------------------------------------------------- | ---------- | ----------------------------------------------------------------------------------------------- | ------- |
| M0  | reproducible baseline: tests, portable corpus, environment script, CI  |            | host workflow runs from a fresh clone without `/home/user/ttkl-env`                             | active  |
| M1  | engine in the production tree, in-process attachment, CLI              |            | same verdicts as the prototype on 489 + 483 TTNN contexts, or every difference explained        | active  |
| M2  | soundness: audit, reference interpreter, regression tests              | M1         | U1 to U12 and all new defects covered by tests; fuzzing finds no wrong satisfied verdict        | active  |
| M3  | trustworthy coverage: complete instruction table, precise invalidation | M1         | no effect is dropped silently; strict handling is the default                                   | active  |
| M4  | contracts: PACK reduce mask, further families, both architectures      | M3         | each has evidence, positive and negative tests; at least one family added without engine change | pending |
| M5  | validation: corpora, mutations, simulators, card                       | M1 to M4   | confusion matrices on labelled sets, every difference explained                                 | pending |
| M6  | diagnostics, documentation, performance, release candidate             | M5         | acceptance gates of the assignment, section 22                                                  | pending |

## Deferred

Runtime monitor in production, residual monitoring, deadlock and balance across threads, Quasar, SMT, an external specification language.
