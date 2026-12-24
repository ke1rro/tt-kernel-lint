# Session handoff

Read this file first when the work continues. Then check `git status`, `git worktree list` and [AGENT_TASKS.md](AGENT_TASKS.md).

## State

| Item              | Value                                                                                                                                                               |
| ----------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Branch            | `feat/unified-verification`                                                                                                                                         |
| Milestones active | M0 (CI and docs left), M2 (task A1), M3 and M4 (P1, task B2)                                                                                                        |
| Agents            | A1 and B2 in the worktrees `/home/user/ttkl-env/wt/{a,b}`. Each keeps `wt/<x>-findings/STATUS.md`                                                                   |
| New assignment    | fuzzing and adversarial validation, recorded as milestone M7 in [ROADMAP.md](ROADMAP.md). It extends the work and does not reorder it                               |
| Not committed     | documents of the user in `docs/` (`01-*` to `09-*`, `README.md`, `claude-research/`, `pipeline.py`, `probe.py`), `tt-isa-documentation/`, the zip. Leave them alone |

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
export TTKL_SFPI_ROOT=/home/user/ttkl-env/sfpi-7.90.0/sfpi TTKL_TT_METAL_ROOT=/home/user/ttkl-env/tt-metal
cmake --build build && ctest --test-dir build -j 8 --output-on-failure
/home/user/ttkl-env/tmp/both.sh NAME [--macros]   # both TTNN corpora, about one minute
```

`/home/user/ttkl-env/tmp/versus.py OLD NEW` compares two results, `gaps.py` lists missing coverage. The portable replacement is `tests/contract/run_corpus.py`.

## Next

1. Library assertions on runtime data keep about 70% of the TTNN contexts undecided. Report them as conditions on the environment.
2. Review and merge A1 and B2.
3. Instruction words with unknown opcode bits (`set_dst_write_addr`).
4. Labelled kernels, LLK corpora and SFPLOADMACRO mode after every change of the engine.
