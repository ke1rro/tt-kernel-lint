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

## Several requirements at one place

An operation can fail several requirements at once, or different ones on different paths. Before this change the report kept only the first of them, so a warning could have hidden an error. Now `SiteReport::failures` keeps every pair of expected and actual values with its number of states. The finding takes the highest severity, and describes a requirement that has it. JSON lists all of them under `failures`, and `everywhere` tells whether the requirement fails in every state.

## Evidence

- The verdicts and all earlier JSON fields are equal before and after the change for all 5,766 contexts of the TTNN and LLK corpora, so the campaign on `2c3f8d5` still holds.
- Of 297 violated places in the corpora, one is a warning: K9 in `reconfig_srca_2_0.cpp`.
- By the stored answers for 3,026 mutants, no invalid mutant has only warnings. The equivalent mutant of `softmax.cpp` (K17) has only warnings. In 35 invalid mutants a warning occurs together with an error.
- `tests/contract/run_cli_checks.py` checks severities, exit statuses and formats.

## Review

An independent review of `c267ac1` found no way to a false exit status 0. It found that SARIF did not mention hidden findings and code that is not covered, that paths in SARIF were not encoded, that a promoted warning could be merged with an error, and that the text left out the path of an error that occurs beside a warning. These points are fixed and tested.

One point is open: status 1 has priority over status 2, so in a log with an error and a thread that was not analyzed, only stderr, the last line of the text and `executionSuccessful` in SARIF show the failure. JSON has no record for that thread.

## Not done

- A configuration file for each project. The branch `feat/ttkl-cli` has one, together with a live capture of JIT commands, on top of the removed checker. Both can be moved to this program.
- K31: `unary_bcast` still gives no finding if the zero flag is wrong. A warning needs another verdict, and so a new campaign.
- Notes about causes list the nearest events that can change the state. If there are several, the analysis does not know which one it was.
