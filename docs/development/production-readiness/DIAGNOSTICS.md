# Diagnostics

The analysis and its presentation are separate. The solver gives a **verdict** for each place, as described in [SUPPORTED_PROPERTIES.md](SUPPORTED_PROPERTIES.md). The report adds a **severity**, a **category** and advice. The user decides with a **policy** what is printed and what fails a build. Severity and policy never change a verdict, and all test campaigns judge verdicts.

| Step     | Code                                          | Result                                                                |
| -------- | --------------------------------------------- | --------------------------------------------------------------------- |
| verdict  | `solver.cpp`, `Judge` in `report_builder.cpp` | `violated-on-all-states`, `undecided` and so on, for each place       |
| severity | `Assess` in `report_builder.cpp`              | error, warning or remark, and a category, for each failed requirement |
| policy   | `DiagnosticPolicy`                            | `--checks`, `--warnings-as-errors`, exit status                       |

## Severity

| Category           | Severity | When                                                                                      |
| ------------------ | -------- | ----------------------------------------------------------------------------------------- |
| `protocol`         | error    | the state of the hardware, or the tiles that the thread holds, are not what is needed     |
| `api-contract`     | error    | an assertion of the library fails                                                         |
| `unverified-value` | warning  | a register or a program comes from elsewhere, and the analysis cannot tell if it is equal |
| `numerical`        | warning  | only some numbers are affected                                                            |
| `input-dependent`  | remark   | the answer depends on data that the thread receives                                       |
| `analysis-limit`   | remark   | the analysis cannot decide the requirement                                                |

A violation on some path only is an error, too. The note about the path says under which conditions it was found. The analysis does not prove that a run takes this path.

There are two sources of warnings:

- **SFPU constants (K17).** The constant was loaded by the init of the same operation with other template arguments, and the thread never loads the values that the operation expects. A constant of another operation, or of none, stays an error.
- **`uncertain_consequences` in `llk_contracts.yaml` (K5, K9).** An entry names a field, optionally the values that may be equivalent, and the reason that the user sees. Add an entry only with a kernel that is right in spite of the mismatch.

These cases are not fixed. The verdict is still a violation, and [KNOWN_LIMITATIONS.md](KNOWN_LIMITATIONS.md) still lists them.

## Configuration file

`.tt-kernel-lint.yaml` in the current directory, or in the nearest parent that has one, sets the policy of a project:

```yaml
Checks: '*,-window-balance'
WarningsAsErrors: 'shared-register-owner'
```

Options of the command line have priority. An unknown key or a glob that matches no rule is an error with status 2. `Format` (`text`, `json` or `sarif`) and `Quiet` are supported as well.

The code comes from `feat/ttkl-cli`, together with the live capture (`capture`, `check` and `-- COMMAND`) and `ttkl-capture-shim`. The keys `MinConfidence`, `ShowClangWarnings` and `Jobs` of that branch are not supported: severities replace the first, `--parse-only --clang-warnings` the second, and the contract checker uses one thread. Changes to the code: the toolchain profile follows the architecture, so Blackhole works, a glob error names the file, failures give status 2, and a capture never deletes a `cache` directory that it did not make.

The live capture was tried on 2026-12-28 with a TTNN program (`ttnn.add` and `ttnn.sqrt` on one tile) on ttsim for Wormhole and Blackhole, with the LLK of the submodule and SFPI 7.90.0. It captured all six threads on both, and the program computed the right value. Both math threads are satisfied, and the other four depend on circular buffers. The trial found that forced headers were searched in the working directory only, which is fixed. With another SFPI release every thread is refused, as intended. A run on a card was not tried.

## Several requirements at one place

An operation can fail several requirements at once, or different ones on different paths. Before this change the report kept only the first of them, so a warning could have hidden an error. Now `SiteReport::failures` keeps every pair of expected and actual values with its number of states. The finding takes the highest severity, and describes a requirement that has it. JSON lists all of them under `failures`, and `everywhere` tells whether the requirement fails in every state.

## Evidence

- The verdicts and all earlier JSON fields are equal before and after the change for all 5,766 contexts of the TTNN and LLK corpora, so the campaign on `2c3f8d5` still holds.
- Of 297 violated places in the corpora, one is a warning: K9 in `reconfig_srca_2_0.cpp`.
- By the stored answers for 3,026 mutants, no invalid mutant has only warnings. The equivalent mutant of `softmax.cpp` (K17) has only warnings. In 35 invalid mutants a warning occurs together with an error.
- `tests/contract/run_cli_checks.py` checks severities, exit statuses and formats.

## Review

An independent review of `c267ac1` found no way to a false exit status 0. It found that SARIF did not mention hidden findings and code that is not covered, that paths in SARIF were not encoded, that a promoted warning could be merged with an error, and that the text left out the path of an error that occurs beside a warning. These points are fixed and tested.

Status 1 has priority over status 2, so in a log with an error and a thread that was not analyzed, look for the threads that were not analyzed. JSON has an object with the verdict `not-analyzed` and the field `error` for each of them, the last line of the text counts them, and SARIF has `executionSuccessful: false`.

## Not done

- The check registry, the reporter and the parallel runner of `feat/ttkl-cli` are not taken, because they belong to the removed checker.
- K31: `unary_bcast` still gives no finding if the zero flag is wrong. A warning needs another verdict, and so a new campaign.
- Notes about causes list the nearest events that can change the state. If there are several, the analysis does not know which one it was.
