# Session handoff

Read this file first when the work continues. Then check `git status`, `git worktree list` and [AGENT_TASKS.md](AGENT_TASKS.md).

## State

| Item              | Value                                                                                                                                                               |
| ----------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Branch            | `feat/unified-verification`                                                                                                                                         |
| Milestones active | M0 (task C1), M1 (task P1, coordinator), M2 (task A1), M3 (task B1)                                                                                                 |
| Agents            | A1, B1, C1 in the worktrees `/home/user/ttkl-env/wt/{a,b,c}`. Each keeps `wt/<x>-findings/STATUS.md`                                                                |
| New assignment    | fuzzing and adversarial validation, recorded as milestone M7 in [ROADMAP.md](ROADMAP.md). It extends the work and does not reorder it                               |
| Not committed     | documents of the user in `docs/` (`01-*` to `09-*`, `README.md`, `claude-research/`, `pipeline.py`, `probe.py`), `tt-isa-documentation/`, the zip. Leave them alone |

## Design decided for M1 and M3

1. The engine lives in `tt_kernel_lint/{include,src}/ttkl/contract/`, namespace `tt::lint::contract`, tool `tt-contract-check`.
2. Hooks are attached in memory from data files in `specs/contracts/`. Headers and data are embedded in the tool.
3. A write to persistent state outside every reporting function is a step of its own. It invalidates the slots whose stating functions program the same bits. `unsupported()` hooks then need no effect of their own.
4. An owner of shared registers is a name with template arguments, not a hash.
5. Silent zones never join with other states.
6. Every write that no contract covers is listed as missing coverage and prevents an unqualified result.

## Next

1. Compare the ported engine with the prototype on the TTNN corpora (`--overlay` of the prototype still works), then commit.
2. Move the attachment into the tool, then change the semantics as listed above.
3. Merge B1 as soon as the effect table is usable.
