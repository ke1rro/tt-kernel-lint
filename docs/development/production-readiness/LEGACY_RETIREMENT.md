# Retirement of the AST checker

Until revision `ec002ae` the repository had two analyzers and three programs. Now `tt-kernel-lint` is the only program, and the engine on LLVM IR is the only engine.

| Until `ec002ae`     | Now                                                                                                   |
| ------------------- | ----------------------------------------------------------------------------------------------------- |
| `tt-contract-check` | `tt-kernel-lint`, with the same options and JSON fields                                               |
| `tt-kernel-lint`    | `tt-kernel-lint --parse-only`, with `--print-translation`, `--ast-dump-filter` and `--clang-warnings` |
| `tt-init-check`     | removed                                                                                               |

Reports and evidence files of earlier revisions keep the old names, because they describe those programs.

## Does the new engine find everything that the old one found?

Yes, on everything that both can analyze. The old checker supported only Wormhole.

| Labelled kernels, 456 threads   | New | Old |
| ------------------------------- | --- | --- |
| 84 threads with a defect: found | 81  | 42  |
| undecided                       | 3   | 1   |
| missed                          | 0   | 41  |
| 372 right threads: reported     | 2   | 55  |

No defect was found only by the old checker.

On the corpora, only the old checker reports something in 92 of 489 TTNN contexts and in 46 of 1,638 LLK contexts. None of these reports is a confirmed defect. [evidence/legacy-parity.json](evidence/legacy-parity.json) has the reason for each group. For eight contexts the reason is only that the new verdict is `incomplete` or `undecided`, so the new engine does not accept them either.

One kind of report is gone on purpose: a cleanup that the API asks for, but that has no effect on the hardware, for example `unary_bcast_uninit` on Wormhole (79 contexts).

## What was removed

- The programs `tt-init-check` and `tt-contract-check`, and the libraries `tt_kernel_lint_analysis`, `tt_kernel_lint_api_lowering`, `tt_kernel_lint_dataflow` and `tt_kernel_lint_kernel_api`.
- The rule database: `specs/api_spec.yaml`, `scripts/generate_rules_db.py`, `rules_db.hpp` and its guide. Its 60 entries for data movement were never used by a check. They are a possible start for such a check.
- The unit tests of the old solver and of its lowering. The kernels for wrappers, branches, loops, constructors and function pointers are labelled kernels of the family `lifecycle`, which the new engine passes.
- The selection of a backend in the test scripts, and the baselines of the old checker and of the prototype. `tests/baseline/ttnn.jsonl.xz` now holds the verdicts of `tt-kernel-lint`, and CI compares with it.

## What was kept

The capture of JIT logs, the translation of compiler commands, the SFPI profiles, their tests, and the inspection of the translated command and of the AST. `ttkl_measure` moved from the research directory to `tests/corpus/`.

## Validation

The complete JSON results for all 972 TTNN contexts are equal before and after the change, except for the times. The unit tests, the labelled kernels and the stored regressions pass.
