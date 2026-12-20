# Kernel protocol analysis manuscript

The draft includes the method section, a worked example and references. The author field is empty. Comments in [main.tex](main.tex) outline the remaining sections. Edit [the section](sections/semantics.tex) and [the TikZ figure](figures/helper.tex) directly.

## Build

For Overleaf, upload the contents of this folder with `main.tex` at the project root and select pdfLaTeX. To prepare a source archive from the repository root, run the following.

```sh
git archive -o report.zip HEAD:paper main.tex references.bib sections figures
```

For a local build, use TeX Live with IEEEtran, the standard PostScript fonts, AMS packages, cite and PGF/TikZ. The reference build used IEEEtran class 1.8b and BibTeX style 1.14. Run these commands from `paper/`.

```sh
pdflatex main.tex
bibtex main
pdflatex main.tex
pdflatex main.tex
```

## Evidence for the manuscript

The analyzer revision is `4316f5fac4d5c3b27bb70bffe16fa8ac9d610f76`. The [API specification](../specs/api_spec.yaml) is version 2.1, paired with TT-Metal `07fac6de536ed428e55db2a700812086bc763ba0`. The [tile operation](https://github.com/tenstorrent/tt-metal/blob/07fac6de536ed428e55db2a700812086bc763ba0/tt_metal/hw/inc/api/compute/eltwise_binary.h) and [register routines](https://github.com/tenstorrent/tt-metal/blob/07fac6de536ed428e55db2a700812086bc763ba0/tt_metal/hw/inc/api/compute/reg_api.h) provide the device programming context. The modeled acceptance conditions come from the project rules.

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
