# Session handoff

Read this file first when the work continues. Then check `git status`, `git worktree list` and [AGENT_TASKS.md](AGENT_TASKS.md).

## State

| Item          | Value                                                                                                                                                               |
| ------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Branch        | `wip/register-uses`. It goes into `feat/unified-verification` by a pull request that the user merges. Never merge directly                                          |
| Milestones    | M0 to M4 done. M5, M6 and M7 are active, see [ROADMAP.md](ROADMAP.md)                                                                                               |
| Agents        | R1 (review) checks the fixes of its own findings. No other agent runs, and the user wants few of them                                                               |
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

## Next

1. Finish the check of the review fixes, then freeze the revision.
2. Final campaign as planned in [FUZZING_AND_ADVERSARIAL_VALIDATION.md](FUZZING_AND_ADVERSARIAL_VALIDATION.md), with seeds that no run has used.
3. Performance numbers on an idle machine, `BENCHMARK_RESULTS.md`.
4. `VALIDATION_REPORT.md` and `PRODUCTION_READINESS_REPORT.md`.
5. Pull request into `feat/unified-verification`.
