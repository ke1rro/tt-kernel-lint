# Wormhole kernel corpus

Use a built TTNN checkout with SFPI 7.90.0 build 1068 and a Python environment with its pytest dependencies. The commands below use the isolated checkout described in [the original measurements](wormhole-pytest.md). Set `TTKL_METAL_ROOT` to the checkout on your machine. Use a separate `TTKL_CORPUS_DIR` for each analyzer or upstream revision. The default is `tt-kernel-lint-captures/corpus`.

## Run the corpus

From the lint repository root with the TTNN Python environment active, use the following commands on this server.

```bash
export TTKL_METAL_ROOT="$PWD/tt-kernel-lint-captures/metal"
python3 -B scripts/run_kernel_corpus.py run --native scripts/wormhole_hosts.json
```

The command reuses local manifests, runs the supplied C++ host programs, collects TTNN unit and nightly operation tests plus kernel library tests, and selects one eligible case per module. Each new capture is analyzed immediately. Rerun the same command to resume. For every collected parameterization, add `--all-cases`. This includes negative and specialized cases and can exceed the available disk space. No test selection guarantees every kernel. Check `reports/coverage.csv` for gaps and use explicit test paths or additional native commands to exercise them.

The host list expects the example executables and `unit_tests_{llk,integration,legacy,api,sfpi}` from a TT-Metal build with `TT_METAL_BUILD_TESTS` and `BUILD_PROGRAMMING_EXAMPLES` enabled. The default build location is `$TTKL_CORPUS_DIR/metal-build`. Use `--build /path/to/build` for another location. Omit `--native scripts/wormhole_hosts.json` to run pytest alone.

For offline replay after the initial inventory, use the following command. It discovers local `pytest.*` and `cli.*` manifests, including captures completed just before an interruption. It reuses saved analysis results. Legacy text-only logs can still be checked with `check_kernels.sh`.

```bash
python3 -B scripts/run_kernel_corpus.py run --offline
```

For a single operation or a model-specific suite, pass its path relative to TT-Metal. The wrapper accepts pytest paths under `tests/`, `models/`, `tt-train/`, `tt_metal/` and `ttnn/`. Use the native command list for any upstream executable, including hosts that require additional model assets or topology. Source files without a working upstream invocation remain uncovered.

```bash
python3 -B scripts/run_kernel_corpus.py run tests/ttnn/unit_tests/operations/pool
```

## Review findings

Open `tt-kernel-lint-captures/corpus/review.csv`. Edit only the **classification** and **evidence** columns. The script appends new findings and retains existing reviews. Each row represents a distinct source, variant, role, location, check and message. The result path points to the complete diagnostic with notes. The matching `.out` and `.err` files contain raw checker output. Each occurrence remains in `reports/diagnostics.csv`, including repeated captures. Regenerate the summary after saving your edits.

```bash
python3 -B scripts/report_kernel_corpus.py
```

## Individual stages

```bash
cmake --build build --target ttkl
export TTKL_METAL_ROOT="$PWD/tt-kernel-lint-captures/metal"
runner=scripts/run_kernel_corpus.py
python3 "$runner" inventory
python3 "$runner" discover tests/ttnn/unit_tests/operations/{pool,fused,matmul,reduce,eltwise}
python3 "$runner" capture --modules '/pool/test_maxpool2d\.py$'
python3 "$runner" replay
python3 scripts/report_kernel_corpus.py
```

## Expanding coverage

- `inventory` records the checkout, loaded bindings, device nodes, compiler profile, checks, binary and rules hashes. Candidate sources come from compute paths, API includes and entry points. Factory references are literal paths. Some files are helpers, some factories construct paths dynamically and some kernels come from generated code. Treat candidate counts as provisional.
- `discover` accepts multiple upstream paths. Inspect collection logs for errors even when pytest returns usable node IDs. Each path keeps its collected IDs in `test_cases.json`.
- `capture` accepts quoted node IDs or a module regular expression. The selector takes one case per matching module after filtering names for negative and specialized tests. Use `--index 1` for the second candidate. Review cases for memory, architecture, device count and runtime before broad runs. A test can compile several kernels, only dispatch helpers, or nothing.
- `native commands.json` accepts a JSON array of command argument arrays. Use absolute paths for built TT-Metal host executables. Commands execute from the selected checkout. For example, use a GoogleTest executable followed by a specific `--gtest_filter=Suite.Case` argument. Use one hardware runner at a time.
- Each capture gets a fresh persistent directory. Runs stop at a 100 GiB disk reserve, a timeout (default 240 seconds) or recognized device errors. Inspect the device and logs before resuming. Rerunning skips recorded attempts including failed ones. Keep the original checkout, SDK and generated files in place.
- `replay` reads completed captures from progress or accepts explicit capture directories with manifests. Use a single replay process. It runs all four checks with one worker in a separate process per kernel variant and TRISC role. It skips saved results. Keep the generated command database intact. A verification failure remains visible even if analysis succeeds.
- Inspect `reports/coverage.csv` for missing sources and use the host factories to choose further cases. Match each capture against actual manifest paths. Identical kernel names in different directories need separate coverage.

## Reading the reports

See the [report field guide](kernel-corpus-reports.md) for row definitions, review labels and a worked example of a missing API rule.

The generated `reports/summary.md` aggregates `captures.csv`, `coverage.csv`, `performance.csv`, `failures.csv`, `diagnostics.csv` and `missing_rules.csv`. Each diagnostic links to a JSON result containing original locations, notes and rejected state origins where available. Adjacent stderr files contain translation and Clang errors. Elapsed times include process startup. Peak RSS is the largest single checker process measured by Linux wait4. Counts include repeated captures. Distinct counts use source, variant and role.

Review against pinned kernel sources, generated arguments, compute headers, Wormhole LLK and `specs/api_spec.yaml`. A passed hardware test does not establish initialization correctness. The first export imports any existing reviews from `reviews.json`. Unreviewed findings remain unresolved. The missing rules table selects the classification `missing API rule`.

## Pilot at bbee6a8

The pilot combined the three baseline operations with 24 additional pytest cases. On TT-Metal 07fac6de536, 26 passed and one skipped. The 27 captures contained 219 contexts, including repeated dispatch kernels. Of 30 distinct sources, 28 had complete analysis and two were partial. Clang failed on three math contexts. Of the 219 contexts, 90 failed capture verification. The verifier looked for forced includes such as `named_ct_arg_map_generated.h` in TRISC directories even when present in the parent include directory. Preserve this discrepancy when interpreting successful replays.

The 216 successful analyses produced 65 diagnostic occurrences, 32 definite and 33 possible. Serial analysis including failed attempts took 180.39 seconds with a median of 0.794 seconds per invocation and peak RSS of 142080 KiB. These are pilot measurements.

### Findings to investigate first

- In `layernorm_sharded.cpp:542,546`, pack waits twice and releases once at 549 in the square-root branch. The second wait violates the modeled exclusive acquisition contract in `reg_api.h:63`. Confirm branch reachability and actual synchronization effects before changing upstream code.
- In `softmax_large_tensor.cpp:303–324`, the conditional accumulator callback changes the reduction configuration via `copy_init` before teardown. Check the runtime accumulation flag and row count. Separately, warnings at 180 and 224 arise from mask setup guarded by last-block or last-element conditions. The solver admits an infeasible next iteration.
- In `ema_compute.cpp:94`, clearing the carry precedes DST acquisition. The call through `ema.h:18` and `llk_math_ema_sfpu_entry.h:23` clears LREG4 in Wormhole `ckernel_sfpu_ema.h:267–270`. Review the rule requiring held DST for this operation.
- In `welford_groupnorm_sharded_v2.cpp`, the two-pass algorithm reuses group-indexed Welford save and restore calls. Check their shared state layout in `welford.h:415–422` before widening the rule. Twelve pilot reports concern that pair.
- The row-major reduction helper uses direct LLK reduce initialization in `reduce_helpers_compute.inl:188–204`. Model this transition before treating later copy-state reports as defects. Likewise, broadcast operations in `chain.inl` use direct LLK setup. See [baseline triage](wormhole-pytest.md).
- Clang rejected calls through `gcd.h:34` and `lcm.h:34` in elementwise math contexts because it could not infer the callable template parameter. These contexts have no checker verdict.
