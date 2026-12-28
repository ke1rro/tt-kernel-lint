# Session handoff

Read this file first when the work continues. Then check `git status`, `git worktree list` and [AGENT_TASKS.md](AGENT_TASKS.md).

## State

| Item          | Value                                                                                                                                                                                                                                        |
| ------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Branch        | `wip/single-engine`. It goes into `feat/unified-verification` by a pull request that the user merges. Never merge directly                                                                                                                   |
| Milestones    | M0 to M4 done. M5, M6 and M7 are active, see [ROADMAP.md](ROADMAP.md)                                                                                                                                                                        |
| Engine        | K5, K17 and K32 to K61 are fixed since the restart, see [PROGRESS.md](PROGRESS.md). Reviews R5 to R10 are finished and their findings are fixed. The final campaign on 2c3f8d5 is finished, see [VALIDATION_REPORT.md](VALIDATION_REPORT.md) |
| Agents        | at most one beside the coordinator, see [AGENT_TASKS.md](AGENT_TASKS.md)                                                                                                                                                                     |
| Not committed | `PROMPT.md` and `tt-isa-documentation/` belong to the user. Leave them alone                                                                                                                                                                 |

## The machine

The work runs in a Kubernetes pod that was replaced on 2026-12-24 at 20:16. Everything outside GitHub was lost, including the results of the campaign that ran then.

- `/mnt/data`, the only directory that would survive, is not mounted. Commit and push often, and before every long run.
- The pod may use 64 GiB of memory, although `free` shows 503 GiB. Run at most 80 to 90 analyses at once.
- The card is a Blackhole p150b. There is no Wormhole card. `ttsim` v1.20.0 is built in `/home/user/ttkl-env/sim`, see its scripts `formats.sh` and `suite.sh`. They use the LLK of the submodule through a directory of links, because TT-Metal takes its sources from `TT_METAL_RUNTIME_ROOT` and not from `TT_METAL_HOME`.
- `/home/user/ttkl-env/` holds what can be made again: `env.sh` (source it first), the corpora, frozen tools, worktrees and results.

## Design decided for M1 and M3

1. The engine lives in `tt_kernel_lint/{include,src}/ttkl/contract/`, namespace `tt::lint::contract`, tool `tt-kernel-lint`.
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
python3 tests/contract/fuzz/fuzz.py --executable build/tt-kernel-lint --seeds 1-1 --budget 100 --regressions --jobs 30
build/tests/ttkl_contract_fuzz --seeds=2000 --first=1 --jobs=16
```

## Final campaign

The campaign of 2026-12-24 is lost, and the one on 0815dc7 was stopped because of review R3. The one on 5621a08 was stopped because of review R5, and none was started on 85bc4a3 because of review R6. The one on bc65b93 was stopped because of review R8. The one on 2c3f8d5 has the fixes for K57 to K61 and is finished. Review R10 looked at all of them except K61. A campaign runs in the worktree `/home/user/ttkl-env/wt/final`, so that edits of the documents do not count as changes. `campaign.py` runs it in batches. After an interruption the same command continues with the missing batches, and it refuses to mix revisions:

```bash
. /home/user/ttkl-env/env.sh
cd /home/user/ttkl-env/wt/final
python3 tests/contract/fuzz/campaign.py /home/user/ttkl-env/results/final --build build --corpus /home/user/ttkl-env/corpus --jobs 76
```

`campaign.json` in that directory records the finished batches, and `summary.txt` adds them up. The results are not in the repository until the summary is copied into the validation report. The input readers and the sanitizers need other builds and run separately.

## Next

0. Pull request 20 is merged. The branch `wip/single-engine` removes the old checker ([LEGACY_RETIREMENT.md](LEGACY_RETIREMENT.md)) and separates verdicts from severities ([DIAGNOSTICS.md](DIAGNOSTICS.md)). The draft is pull request 21, and the diagnostics are reviewed. Next: look at the CI of the branch, then the points under "Not done" there.
1. Try the live capture with a TT-Metal host program. It comes from `feat/ttkl-cli`, which can be closed after pull request 21 if nothing else in it is needed.
2. The definite violations for right kernels: K17 first, because it occurred in the campaign, then K5 and K9. They keep the first pass criterion from being met.
3. A decision by the authors of the library about K31.
4. A new campaign needs new seeds: kernels from 6001, relations from 401, solver from 8,700,000. A change of the tool after 2c3f8d5 needs one.
