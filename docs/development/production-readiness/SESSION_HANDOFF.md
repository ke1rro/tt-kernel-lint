# Session handoff

Read this file first when the work continues. Then check `git status`, `git worktree list` and [AGENT_TASKS.md](AGENT_TASKS.md).

## State

| Item          | Value                                                                                                                                                               |
| ------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Branch        | `wip/register-uses`. It goes into `feat/unified-verification` by a pull request that the user merges. Never merge directly                                          |
| Milestones    | M0 to M4 done. M5, M6 and M7 are active, see [ROADMAP.md](ROADMAP.md)                                                                                               |
| Agents        | none runs. The review R1 is finished, and all its findings are fixed. The user wants few agents                                                                     |
| Not committed | documents of the user in `docs/` (`01-*` to `09-*`, `README.md`, `claude-research/`, `pipeline.py`, `probe.py`), `tt-isa-documentation/`, the zip. Leave them alone |
| Not ours      | `docs/research/unified-verification/09-related-work.md` has a change that nobody of us made (a character in a link). Do not commit or restore it                    |

## Design decided for M1 and M3

1. The engine lives in `tt_kernel_lint/{include,src}/ttkl/contract/`, namespace `tt::lint::contract`, tool `tt-contract-check`.
2. Hooks are attached in memory from data files in `specs/contracts/`. Headers and data are embedded in the tool.
3. A write to persistent state outside every reporting function is a step of its own. It invalidates the slots whose stating functions program the same bits. `unsupported()` hooks then need no effect of their own.
4. An owner of shared registers is a name with template arguments, not a hash.
5. Silent zones never join with other states.
6. Every write that no contract covers is listed as missing coverage and prevents an unqualified result.
7. Operand fields name their registers in `fields:` of `specs/contracts/llk_contracts.yaml`. The names are looked up in `cfg_defines.h` of the analyzed tree.
8. Shared registers include the SFPLOADMACRO configuration. The sequence content decides which templates an operation uses.

## Reproduce the state

```bash
export TTKL_SFPI_ROOT=/path/to/sfpi TTKL_TT_METAL_ROOT=/path/to/tt-metal
cmake -S . -B build -G Ninja -DBUILD_KERNELS=OFF && cmake --build build -j 30
ctest --test-dir build -j 30 --output-on-failure
python3 tests/contract/fuzz/fuzz.py --executable build/tt-contract-check --seeds 1-1 --budget 100 --regressions --jobs 30
build/tests/ttkl_contract_fuzz --seeds=2000 --first=1 --jobs=16
```

## Final campaign

It runs on the frozen tool of `42ba8b7`. Later commits only reject deeply nested contract files, shorten the text report, and correct test scripts. The JSON answers for 972 TTNN and 402 LLK contexts are identical. Results are in `/home/user/ttkl-env/tmp/campaign/final/` (`log.txt` first).

| Part                                  | State                                                                                                      |
| ------------------------------------- | ---------------------------------------------------------------------------------------------------------- |
| Solver, input readers, sanitizers     | done, see the validation report                                                                            |
| Generated kernels, seeds 2001 to 4000 | running since 18:49                                                                                        |
| Mutants, both splits                  | running again since 19:10 with corrected scripts. The first run was invalid (E7 in [ISSUES.md](ISSUES.md)) |
| Relations, seeds 201 to 300           | starts when the mutants are done                                                                           |

## Next

1. Compare the results with the pass criteria in [FUZZING_AND_ADVERSARIAL_VALIDATION.md](FUZZING_AND_ADVERSARIAL_VALIDATION.md). Look at the compile failures first, not only at the exit status. K5 and K17 are open, so criterion 1 is not fully met. Say so in the report.
2. CTest and all labelled kernels on the last revision.
3. Performance numbers on an idle machine, `BENCHMARK_RESULTS.md`.
4. `VALIDATION_REPORT.md` and `PRODUCTION_READINESS_REPORT.md`. Drafts: `/home/user/ttkl-env/tmp/validation_draft.md` and `readiness_draft.md`.
5. Pull request from `wip/register-uses` into `feat/unified-verification`. The user merges it.
