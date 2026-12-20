# Reading the Wormhole kernel corpus reports

Start with `reports/coverage.csv` to find a kernel, `reports/performance.csv` to see which roles ran, and `reports/diagnostics.csv` to read the findings. **Edit only `review.csv`** in the corpus root. The files under `reports/` are regenerated from saved captures, checker results and review decisions.

Paths below are relative to `tt-kernel-lint-captures/corpus/` or your chosen `TTKL_CORPUS_DIR`. The examples use TT-Metal `07fac6de536` and ttkl `bbee6a8`. Counts change as you [run more workloads](kernel-corpus.md).

## What does “missing API rule” mean?

A reviewer found evidence that the kernel performs an operation whose effect on the tracked state is missing from the checker's model. The API can exist in TT-Metal, compile successfully and execute on hardware. The missing piece is the rule telling ttkl how the operation changes state.

Consider the unpack finding for `layernorm_large_tensor.cpp`, variant `918289098839377089`.

1. **What ttkl saw.** At `ttnn/cpp/ttnn/kernel_lib/eltwise/core/chain.inl:1465`, the kernel calls `add_tiles_bcast`. Its [API rule](../specs/api_spec.yaml#L541) requires an unpack state of `add_bcast_rows`, `add_bcast_cols`, `add_bcast_scalar` or `bcast_generic`. None of the states ttkl tracked at that call satisfied the requirement. It reported a definite violation.
2. **What the source shows.** The initializer at `chain.inl:1412–1419` calls the low-level kernel (LLK) functions `llk_unpack_AB_init` for unpack and `llk_math_eltwise_binary_init` for math directly. Compare the broadcast dimension and operation with the wrapper setup in `api/compute/bcast.h:359–455`.
3. **What is missing.** The specification models the broadcast operation and wrapper setup, but lacks the state transitions for those direct LLK calls. The warning points to the later use. The model gap is at the earlier setup. See the [layernorm investigation](wormhole-pytest.md).

### How rows enter `reports/missing_rules.csv`

This file contains every occurrence from `reports/diagnostics.csv` whose classification is exactly `missing API rule`. It has the same columns. The eight rows in the example snapshot cover add, subtract and multiply sites across two layernorm kernels and two roles. **Eight rows do not imply eight missing APIs.** Several warnings can share a cause. An unmodeled call that produces no diagnostic will never appear here.

The label comes from review data. The pilot seeded classifications using patterns such as kernel name and confidence. Treat those as preliminary judgments. The report does no independent comparison of all TT-Metal functions against the YAML.

Before applying this label, trace the reported role through the generated variant, identify the earlier call, check its implementation in the pinned headers and compare its effect with the rules. Record the call, location, expected state and evidence that the path executes. If the rule already exists but requires the wrong state, investigate an incorrect rule. If the evidence is incomplete, leave the row unresolved.

## What counts as one result?

| Term             | Meaning                                                                                                                       |
| ---------------- | ----------------------------------------------------------------------------------------------------------------------------- |
| Source           | A kernel source path. Two files with the same basename in different directories count separately.                             |
| Capture          | One registered JIT run of a pytest case or native command. It can contain many kernels or zero compute contexts.              |
| Variant          | The compilation identifier recorded for a kernel. Keep it as text in spreadsheets to preserve all digits.                     |
| Context          | One manifest entry in one capture for a kernel variant and one role, usually unpack, math or pack. Repeated runs count again. |
| Occurrence       | One diagnostic emitted in one context. A successful analysis can produce zero or many occurrences.                            |
| Distinct finding | One combination of source, variant, role, site, check and exact message. Repeated captures share the review decision.         |

For example, filter `performance.csv` by capture `pytest.wFlYqmBt` and kernel `compute_pool_2d`. Variant `9883374133586638185` has three rows. All three analyses succeeded. The unpack result still reports `tilize_ab [dirty]` at kernel exit on line 265. The hardware test passed. These observations answer separate questions about execution, analysis completion and compliance with the modeled pairing rule.

## How to read each file

### `reports/captures.csv` — which workloads ran?

One row per capture registered for replay. `capture` is the directory name used across reports. `node` is the pytest case ID or native command. `outcome` comes from the pytest or GoogleTest summary in `jit.log`. If unavailable, native commands use the host exit code and pytest shows `unknown`.

`child_exit` is the workload's exit code. `verified` is the overall capture manifest verdict. `contexts` counts all manifest entries, including failed or pending analyses. A skipped test can exit successfully. A passing test can still have an incomplete capture.

### `reports/coverage.csv` — which sources have evidence?

One row per source in the candidate inventory or observed in a capture. The inventory uses compute directory names, compute API references and kernel entry point patterns. It can include helpers and miss generated or unusually named kernels. In the example snapshot, 695 candidates plus 13 additional observed paths produced 708 rows.

| Status        | Meaning                                                                                                                               |
| ------------- | ------------------------------------------------------------------------------------------------------------------------------------- |
| `uncovered`   | No captured context. The reason may flag a helper or a macro hiding the entry point.                                                  |
| `unsupported` | No captured context and the path contains `/blackhole/` or `/quasar/`. This is a path heuristic.                                      |
| `captured`    | Contexts exist, but none has a successful analysis yet.                                                                               |
| `partial`     | At least one analysis succeeded, but some capture and variant combination lacks a successful role or has a failed or pending context. |
| `analyzed`    | Every observed capture and variant combination has successful unpack, math and pack analyses with no failed or pending entries.       |

`variants` counts distinct observed variant IDs for this source across captures. `factories` lists files containing a literal reference to the source path. Dynamically constructed references may be absent. `reason` explains gaps. Coverage uses analysis completion, independently of capture verification and diagnostics. Even `analyzed` says nothing about variants that were never exercised.

### `reports/performance.csv` — did this context finish?

One row per manifest entry. Use `capture`, `source`, `kernel`, `variant` and `role` to identify it. `outcome` repeats the workload outcome. Here `verified` is the individual context verdict. It can differ from the overall capture verdict.

`analyzed=True` means ttkl exited successfully and reported exactly one analyzed context. A missing result also appears as `False`. Check `failures.csv` to distinguish pending work from failure. `seconds` measures elapsed analysis time including process startup. `rss_kib` is peak resident memory for that checker process in KiB. Missing measurements default to zero.

`result` points to `results/<capture>/<index>.json`. The index is the zero-based position in the capture's `manifest.json`. Adjacent `.out` and `.err` files preserve stdout and stderr.

### `reports/failures.csv` — where did work stop or verification fail?

One row per recorded issue. `stage` identifies the step, `node` identifies the workload or collection path, and `detail` points to the supporting file. `capture` can be blank before capture succeeds.

| Stage                       | Interpretation                                                                                                                                   |
| --------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------ |
| `collection`                | Pytest collection returned a nonzero exit code. Inspect the collection log for usable cases and errors.                                          |
| `capture or pending replay` | A scheduled attempt has no capture or its capture has yet to enter the replay registry.                                                          |
| `child`                     | The workload exited nonzero. This takes precedence over a failed manifest verdict for the same run.                                              |
| `verification`              | The workload exited zero but the manifest failed verification. Inspect the manifest for missing files or other issues. Replay may still succeed. |
| `pending replay`            | A registered context has no saved result. The referenced stderr file may not exist yet.                                                          |
| `analysis`                  | A saved result failed the analysis success criteria. Check stderr and the result JSON before drawing conclusions about the kernel.               |

One capture can contribute several issues. A failed analysis gives no clean verdict. A checker finding belongs in the diagnostics table.

### `reports/diagnostics.csv` — what did ttkl report?

One row per occurrence. The context columns match `performance.csv`. `source` identifies the top-level kernel, while `site` gives the file, line and column of the reported event, often inside a shared header. `check` names the checker and `message` describes the requirement and observed state. Open `result` for notes and origins of rejected states where available.

`confidence` describes the modeled states reaching the event. For an initializer check, `definite` means all tracked alternatives violate the requirement. `possible` means the checker found both acceptable and rejected alternatives. These alternatives can come from different control-flow paths. They need not be active simultaneously. Neither label proves that a failing path executes on hardware.

`classification` and `evidence` come from the review record. They express the reviewer's interpretation separately from the checker's confidence.

### `review.csv` — what have we concluded?

One editable row per distinct finding. New findings are appended. Existing rows retain the original example capture and result, even when later occurrences match. Old rows may remain after a finding disappears from the current reports. New rows use a matching pilot decision from `reviews.json` when available and otherwise start as `unresolved`.

These are the labels used in the pilot. They are free text, so consistent spelling matters.

| Classification                 | When to use it                                                                                                         |
| ------------------------------ | ---------------------------------------------------------------------------------------------------------------------- |
| `unresolved`                   | More evidence is needed to identify the cause.                                                                         |
| `missing API rule`             | An operation's relevant effect is absent from the model.                                                               |
| `suspected incorrect API rule` | An existing rule appears inconsistent with the implementation, pending confirmation.                                   |
| `incorrect API rule`           | Evidence shows that an existing rule encodes the wrong requirement or effect.                                          |
| `control-flow false positive`  | The path producing the rejected state is infeasible for this variant. Record the guard or trip count that excludes it. |
| `analysis limitation`          | The checker cannot represent relevant behavior precisely enough to decide the case.                                    |
| `specification violation`      | The kernel conflicts with the current written rule. The hardware impact may remain unknown.                            |
| `suspected kernel defect`      | Source and API evidence point to a kernel issue that still needs confirmation.                                         |

Edit `classification` and `evidence`, save, then run `python3 -B scripts/report_kernel_corpus.py` from the repository root. This refreshes all reports without running hardware tests. To count distinct reviewed findings for a category, use the six identifying fields above on the current diagnostics. To count underlying bugs, group by cause after reviewing the evidence.

### `reports/summary.md` — what do the totals mean?

The header records revisions, registered captures, context rows and successful analyses. The distinct source, variant and role count collapses repeated captures and includes unsuccessful contexts. The distinct diagnostic count uses the six review fields.

In the example snapshot, 66 captures produced 480 contexts. Of those, 466 succeeded and 14 failed. Coverage counted 53 fully analyzed sources and two partial sources. The 123 diagnostic occurrences represented 113 distinct findings. The diagnostics and review sections count occurrences, so repeated captures increase their totals.

Disk use covers registered capture directories. Capture time sums scheduled attempts with progress records, which may exclude imported captures. Analysis time includes nonzero measurements from failed and successful attempts. Peak RSS is the largest individual process measurement. The slowest list ranks individual contexts, including repeats.
