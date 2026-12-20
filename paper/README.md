# Kernel protocol analysis manuscript

The [introduction](sections/introduction.tex) motivates the checker with an initialization mismatch. [Background and related work](sections/background.tex) covers protocol analysis and TT-Metal tooling. The remaining sections describe [Wormhole architecture](sections/architecture.tex) and [kernel protocol analysis](sections/semantics.tex). The author block follows the previous report. The [results](sections/results.tex) distinguish corpus measurements from the controlled replays below. The [analysis limits and conclusion](main.tex) follow the results. Edit [the hardware diagram](figures/wormhole-architecture.drawio) in Draw.io and export a cropped vector [PDF](figures/wormhole-architecture.pdf) at column width. The [worked example](figures/helper.tex) uses TikZ.

## Build

For Overleaf, upload the contents of this folder with `main.tex` at the project root and select pdfLaTeX. To prepare a source archive from the repository root, run the following.

```sh
cd paper
zip ../report.zip main.tex references.bib sections/*.tex figures/*.tex figures/*.pdf
```

For a local build, use TeX Live with IEEEtran, the standard PostScript fonts, AMS packages, cite and PGF/TikZ. The reference build used IEEEtran class 1.8b and BibTeX style 1.14. Run these commands from `paper/`.

```sh
pdflatex main.tex
bibtex main
pdflatex main.tex
pdflatex main.tex
```

## Evidence for the manuscript

The analyzer revision for the controlled replay is `4316f5fac4d5c3b27bb70bffe16fa8ac9d610f76`. The [API specification](../specs/api_spec.yaml) is version 2.1, paired with TT-Metal `07fac6de536ed428e55db2a700812086bc763ba0`. The [tile operation](https://github.com/tenstorrent/tt-metal/blob/07fac6de536ed428e55db2a700812086bc763ba0/tt_metal/hw/inc/api/compute/eltwise_binary.h) and [register routines](https://github.com/tenstorrent/tt-metal/blob/07fac6de536ed428e55db2a700812086bc763ba0/tt_metal/hw/inc/api/compute/reg_api.h) provide the device programming context. The modeled acceptance conditions come from the project rules.

The comparison with TT-Metal uses its [kernel analysis workflow](../tt-metal/tech_reports/code-indexing/kernel-clang-tidy.md), [circular-buffer audit](../tt-metal/tt_metal/tt-llk/.claude/tools/llk-audit/llkaudit/checks/cb_sync.py#L66-L115), [Wormhole binary operation hooks](../tt-metal/tt_metal/hw/ckernels/wormhole_b0/metal/llk_api/llk_math_binary_api.h) and [runtime checks](../tt-metal/tt_metal/tt-llk/tools/include/sanitizer/impl.h#L573-L602). The audit counts call sites per buffer in one function. The manuscript compares mechanisms only. The replay below exercises our checker alone.

The [capture parser](../tt_kernel_lint/src/ttkl/jit_capture.cpp) identifies compute variants and roles. The [translator](../tt_kernel_lint/src/ttkl/translator.cpp), [Wormhole profile](../tt_kernel_lint/src/ttkl/wormhole_profile.cpp), [toolchain checks](../tt_kernel_lint/src/ttkl/sfpi_toolchain.cpp) and [in-memory front end](../tt_kernel_lint/src/ttkl/frontend.cpp) define the replay environment. Run `.venv/bin/python scripts/generate_rules_db.py --check` to verify the [generated tables](../tt_kernel_lint/include/ttkl/kernel_api/rules_db.hpp). The 754 descriptors include operations outside the analyzed compute roles. Report measured kernel coverage separately.

Figure 1 adapts the supplied Blackhole drawing from the TT-wavelet paper. Panel (a) follows the [Wormhole B0 physical grid](https://github.com/tenstorrent/tt-isa-documentation/blob/be833101031d0c8f1ae5fdbdc9cca2539127f3d2/Diagrams/Out/NoC_Layout.svg). Product configurations can disable tiles. Empty sites retain network routers. Panel (b) uses dashed arrows for compilation, following the [role definitions](https://github.com/tenstorrent/tt-metal/blob/07fac6de536ed428e55db2a700812086bc763ba0/tt_metal/llrt/hal/tt-1xx/hal_1xx_common.cpp#L42-L50) and [wrapper generator](https://github.com/tenstorrent/tt-metal/blob/07fac6de536ed428e55db2a700812086bc763ba0/tt_metal/jit_build/genfiles.cpp#L808-L841). Cached builds may reuse binaries. Panel (c) uses solid arrows for data in [the example kernel](../example_kernel/device/compute/add_compute.cpp). It shows the [matrix unit's addition path](https://github.com/tenstorrent/tt-isa-documentation/blob/be833101031d0c8f1ae5fdbdc9cca2539127f3d2/WormholeB0/TensixTile/TensixCoprocessor/ELWADD.md) and [packing](https://github.com/tenstorrent/tt-metal/blob/07fac6de536ed428e55db2a700812086bc763ba0/tt_metal/hw/inc/api/compute/pack.h#L87-L94). The vector unit and synchronization steps are omitted.

| Question                    | Implementation and checks                                                                                                                                                                                                                                                                                                                                                         |
| --------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| What reaches the solver?    | [CLI](../tt_kernel_lint/tools/tt-init-check/main.cpp) selects a translated context and role schema. [FindEntry, ResolveCallee, ResolveInstruction and Lower](../tt_kernel_lint/src/ttkl/check/checker.cpp) construct the [IR](../tt_kernel_lint/include/ttkl/analysis/program.hpp). [VerifyProgram](../tt_kernel_lint/src/ttkl/analysis/program.cpp) checks references and masks. |
| What do the masks encode?   | [ApiFactSchema](../tt_kernel_lint/src/ttkl/analysis/kernel_api_lowering.cpp) builds per-role encodings and lowers guards and resets. [Identity, Reset, ComposeInPlace, JoinInPlace, IsBelow and Apply](../tt_kernel_lint/src/ttkl/analysis/transfer_function.cpp) implement the equations. Weak updates and filters also exist as primitives. This example uses neither.          |
| Which states reach a guard? | [CoreSolver, SolveFacts, Check and AttachOrigins](../tt_kernel_lint/src/ttkl/analysis/solver.cpp) compute summaries, propagate prefixes and classify rejected facts. [The path oracle](../tests/cpp/analysis/mop_oracle_test.cpp) and [origin tests](../tests/cpp/analysis/origin_test.cpp) provide finite checks. They do not establish end-to-end soundness.                    |

The second edition of the Dragon Book (ISBN 0-321-48681-1) provides the theoretical background for control-flow graphs, data-flow analysis and procedure summaries. The manuscript uses the inclusion order with union as join. Its keep mask is the complement of the kill set. The role-specific slices, guarded events, prefix keys and diagnostic classes describe this implementation.

## Replaying the example

Use a scratch copy of [the addition kernel](../example_kernel/device/compute/add_compute.cpp) in the [reconstructed Wormhole fixture](../tests/cpp/wormhole_integration_test.cpp#L155-L181). The local replay used the Release checker, real TT-Metal headers and the SFPI 7.90.0 profile. Preserve the startup, buffer waits, pack and release operations. Define the figure’s helper above the kernel. Move the acquire, addition and commit into that helper and call it with the two input buffer identifiers. Replace the original initializer with the branch in the figure.

In the excerpt, `flag` denotes the expression `get_arg_val<uint32_t>(0)`. The caller’s `a` and `b` stand for `cb_in0` and `cb_in1`. The drawing omits unrelated buffer operations. Point the generated wrapper at the scratch source and expand the fixture log paths. From the repository root, with the case directory in `CAPTURE`, run the following.

```sh
build/tt-init-check --input-log "$CAPTURE/test.log" --kernel add_compute --role math
```

| Caller before the helper                   | Observed Math diagnostic           | Origin                     | Exit status |
| ------------------------------------------ | ---------------------------------- | -------------------------- | ----------- |
| Branch between addition and multiplication | Possible violation at the addition | Multiplication initializer | 1           |
| Multiplication only                        | Definite violation at the addition | Multiplication initializer | 1           |
| Addition only                              | No finding                         | None                       | 0           |

The replays emitted Clang warnings for device headers. The test uses an unconstrained runtime input for static analysis. It does not establish that a host supplies that argument or that the code ran on a device. No performance or detection-rate claims follow from these three cases.

## Replaying the predicate counterexample

Start with the branching example above. Store the unconstrained runtime input once as `const bool flag = get_arg_val<uint32_t>(0) != 0;` and use `if (flag)` for the initializer branch. Duplicate `emit` as `product`, changing only `add_tiles` to `mul_tiles` in its body. After both buffer waits, replace the unconditional call with the following choice.

```cpp
if (flag)
    emit(cb_in0, cb_in1);
else
    product(cb_in0, cb_in1);
```

For the second variant, change only this last test to `if (!flag)`. Reuse the Math replay command above for each scratch source. With both Boolean inputs admitted, the first variant pairs each operation with its matching initializer. The second always selects the opposite operation. This follows directly from the two tests of the same immutable value.

Both replays returned 1. Each reported two possible mode violations. The addition rejected multiplication and the multiplication rejected addition. Both pointed to the opposite initializer in the caller. These are checker observations on reconstructed contexts, with Clang device-header warnings. The feasible pairings follow from the source, without executing either kernel on hardware.

[Lower](../tt_kernel_lint/src/ttkl/check/checker.cpp) retains predecessor edges and selected calls. [UpdateBlock and Check](../tt_kernel_lint/src/ttkl/analysis/solver.cpp) join predecessor transfers and test one attribute at a time. The solver tracks possible values for each attribute independently. An inclusion proof for all source executions would additionally require faithful translation, complete relevant effects and valid protocol rules.

## Corpus and host checks

The Wormhole benchmark export identifies checker revision `bbee6a805b1` and TT-Metal `07fac6de536`. The source review and the LLK Sanitizer host check use that TT-Metal revision. The [softmax case study](sections/results.tex) describes the host test and its three controls. The original checker revision and generated corpus translation units were unavailable for a full rerun.

Count distinct source paths in `performance.csv`, then group by source and variant, then by source, variant and role. A source is complete if all its captured combinations completed. Count repeated attempts separately for timing. Join `diagnostics.csv` to `performance.csv` by result path before grouping repeated reports. Use the context verification flag for each run. Whole-capture verification is a separate measure.
