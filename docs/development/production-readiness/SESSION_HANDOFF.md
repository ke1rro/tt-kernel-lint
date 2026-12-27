# Session handoff

Read this file first when the work continues. Then check `git status`, `git worktree list` and [AGENT_TASKS.md](AGENT_TASKS.md).

## State

| Item          | Value                                                                                                                                                                                                                       |
| ------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Branch        | `wip/register-uses`. It goes into `feat/unified-verification` by a pull request that the user merges. Never merge directly                                                                                                  |
| Milestones    | M0 to M4 done. M5, M6 and M7 are active, see [ROADMAP.md](ROADMAP.md)                                                                                                                                                       |
| Engine        | K5, K17 and K32 to K56 are fixed since the restart, see [PROGRESS.md](PROGRESS.md). Reviews R5 to R7 are finished and their findings are fixed. The final campaign started on bc65b93 on 2026-12-27 at 20:14 UTC, see below |
| Agents        | at most one beside the coordinator, see [AGENT_TASKS.md](AGENT_TASKS.md)                                                                                                                                                    |
| Not committed | `PROMPT.md` and `tt-isa-documentation/` belong to the user. Leave them alone                                                                                                                                                |

## The machine

The work runs in a Kubernetes pod that was replaced on 2026-12-24 at 20:16. Everything outside GitHub was lost, including the results of the campaign that ran then.

- `/mnt/data`, the only directory that would survive, is not mounted. Commit and push often, and before every long run.
- The pod may use 64 GiB of memory, although `free` shows 503 GiB. Run at most 80 to 90 analyses at once.
- The card is a Blackhole p150b. There is no Wormhole card. `ttsim` v1.20.0 is built in `/home/user/ttkl-env/sim`, see its scripts `formats.sh` and `suite.sh`. They use the LLK of the submodule through a directory of links, because TT-Metal takes its sources from `TT_METAL_RUNTIME_ROOT` and not from `TT_METAL_HOME`.
- `/home/user/ttkl-env/` holds what can be made again: `env.sh` (source it first), the corpora, frozen tools, worktrees and results.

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

The campaign of 2026-12-24 is lost, and the one on 0815dc7 was stopped because of review R3. The one on 5621a08 was stopped because of review R5, and none was started on 85bc4a3 because of review R6. The final one started on bc65b93 on 2026-12-27 at 20:14 UTC. Later commits change only documents, unless [PROGRESS.md](PROGRESS.md) says otherwise. It runs in the worktree `/home/user/ttkl-env/wt/final`, so that edits of the documents do not count as changes. `campaign.py` runs it in batches. After an interruption the same command continues with the missing batches, and it refuses to mix revisions:

```bash
. /home/user/ttkl-env/env.sh
cd /home/user/ttkl-env/wt/final
python3 tests/contract/fuzz/campaign.py /home/user/ttkl-env/results/final --build build --corpus /home/user/ttkl-env/corpus --jobs 76
```

`campaign.json` in that directory records the finished batches, and `summary.txt` adds them up. The results are not in the repository until the summary is copied into the validation report. The input readers and the sanitizers need other builds and run separately.

## Next

1. Finish the final campaign on bc65b93, then run the input readers and the sanitizers. Compare with the pass criteria in [FUZZING_AND_ADVERSARIAL_VALIDATION.md](FUZZING_AND_ADVERSARIAL_VALIDATION.md). Look at the compile failures first, not only at the exit status.
2. Performance numbers on an idle machine, `BENCHMARK_RESULTS.md`.
3. `VALIDATION_REPORT.md` and `PRODUCTION_READINESS_REPORT.md`.
4. Pull request from `wip/register-uses` into `feat/unified-verification`. The user merges it.
