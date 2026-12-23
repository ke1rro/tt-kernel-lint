# Agent Instructions — tt-kernel-lint

## Required rules

1. **All applicable pre-commit hooks must pass.** Run `.venv/bin/pre-commit run --files <changed-files...>` on every changed file, including new files. Fix failures, review any automatic edits, and rerun the checks. Never bypass a hook. Report any check that could not run.
2. **Write comments only on public interfaces for other developers.** Document the contract callers need, including ownership, preconditions, return values, and failure behavior where relevant. Avoid comments in implementations, private helpers, and tests. Express intent through names, small functions, and focused tests.

These instructions apply to the repository root and all subdirectories. Follow them when writing, modifying, reviewing, or generating code. Prefer a small, correct, reviewable change over a broad refactor.

## Project mission

`tt-kernel-lint` uses C++ and LLVM/Clang to analyze Tenstorrent device kernels statically. The initial target is **Wormhole** with SFPI GCC/JIT compute-kernel compilation contexts. Keep target-specific decisions local so additional targets can be supported later.

Prioritize, in order: **semantic correctness**, **reproducibility**, **maintainability**, **performance**, and **minimal dependencies**. A successful Clang parse alone does not prove that an SFPI GCC compilation context was translated correctly.

## Project Philosophy

Treat `tt-kernel-lint` as HPC systems software. This static sanitizer detects correctness issues in low-level Tenstorrent kernels. Keep execution predictable, memory use bounded by the analysis workload, and the implementation simple enough to verify.

Evaluate changes against three measures on representative inputs.

- **Detection correctness.** Verify that known bugs trigger the expected diagnostic and that corrected kernels pass. Track false positives, missed defects, unknown values, and unanalyzed contexts separately.
- **Runtime overhead.** Measure the time static analysis adds to the host workflow. Compare wall time per JIT context and across the same corpus. Report any device instrumentation cost separately if instrumentation is involved.
- **Memory overhead.** Compare peak resident memory and how it scales with graph size and the number of contexts. Investigate allocation counts and retained memory when profiling identifies a bottleneck.

## Implementation Guidelines

- Consider computational complexity, memory access patterns, and cache locality when choosing data structures. Avoid unnecessary allocations, copies, temporary objects, and data conversions.
- Keep hot paths lean. Avoid repeated work, redundant branches, and unnecessary synchronization in per-context, per-node, and fixed-point loops.
- Validate each invariant at the boundary where it becomes established. For example, verify incoming IR before solving and rely on that guarantee during traversal. Recheck an invariant when a transformation can invalidate it.
- Prefer direct implementations. Introduce a class, template, wrapper, or architectural layer only when it solves a concrete problem in the current code.
- Preserve semantic correctness when optimizing. Explain the expected cost reduction and benchmark consequential changes using the same inputs, build configuration, and worker count. Confirm that analyzed contexts and expected diagnostics are preserved.

## Testing Strategy

Keep the suite compact and maintainable. Choose tests by the behavior, failure scenario, or correctness guarantee they protect. Test counts and coverage percentages alone cannot establish detection quality.

- Prefer focused integration tests and representative end-to-end cases that exercise the path from a captured compilation context to a diagnostic.
- Use targeted unit tests for nontrivial algorithms, critical invariants, and difficult edge cases. A new helper alone does not justify a new test.
- Extend existing cases or fixtures when practical. When a bug exposes a gap, add the smallest regression case that fails before the fix and passes afterward.
- Avoid redundant cases, excessive mocking, trivial assertions, and combinatorial expansion unless the interaction itself is a credible source of defects.

## Ground Truth and Reference Sources

Ground implementation decisions in established compiler theory, Tenstorrent's software stack, and the semantics of the target hardware.

### Compiler Theory

Use *Compilers: Principles, Techniques, and Tools* by Aho, Lam, Sethi, and Ullman as a primary theoretical reference for control flow graphs, basic blocks, data-flow analysis, reaching definitions, liveness, intermediate representations, static analysis, and program transformations. Prefer established algorithms and formal definitions. Adapt or replace them when a concrete technical reason justifies doing so.

### Tenstorrent Software Stack

Use the [TT-Metal repository](https://github.com/tenstorrent/tt-metal), its source code, and official documentation for the kernel programming model, memory and data movement, synchronization, runtime behavior, and hardware interfaces. Read the relevant implementation when documentation is incomplete or ambiguous. API names and comments alone do not establish implementation behavior.

### Instruction Set Architecture

Consult the [Tenstorrent ISA documentation](https://github.com/tenstorrent/tt-isa-documentation) when working with instruction semantics, registers, memory operations, execution ordering, or hardware constraints. Do not infer Tenstorrent hardware behavior from conventional CPU or GPU architectures.

### Reference Policy

- Consult relevant primary documentation and source code before implementing architecture-dependent logic. Use the target architecture and software revision associated with the task.
- Distinguish documented guarantees from behavior observed in a particular implementation or experiment. Record the source and revision that support a decision.
- Identify undocumented behavior and unresolved assumptions explicitly. Investigate conflicting sources rather than silently choosing an interpretation.
- Make decisions traceable to established theory, documented architectural guarantees, or verified implementation behavior.

## Source of truth and mandatory checks

Before changing code, inspect the repository's actual configuration rather than assuming standard defaults:

- `.pre-commit-config.yaml` — authoritative list of hooks and their file filters.
- `.clang-format` — **authoritative formatting style**, even where it differs from Google style. Never replace it with `-style=Google`, reformat the entire repository, or change formatting options without an explicit request.
- `.clang-tidy` — authoritative enabled/disabled checks and check options. Do not substitute a generic Google or LLVM preset.
- `CMakeLists.txt` and related CMake files — authoritative build configuration, compile database location, and project C++ standard.
- Local code and tests — established API and naming conventions where these are consistent.

Use the **Google C++ Style Guide** as the baseline for naming, API design, documentation, and general readability **except where the repository's formatter, tooling configuration, or established local conventions take precedence**. Never use the Google formatter in place of this project's `.clang-format`.

### Check whether hooks actually cover changed files

The `clang-format` and `clang-tidy` hooks currently select C++ files under `tt_kernel_lint/include/` and `tt_kernel_lint/src/`. Run both checks directly for changed files under `tests/cpp/` and `tt_kernel_lint/tools/`. Confirm the current filters in `.pre-commit-config.yaml` each time.

For each C++ change:

1. Verify the hook `files` patterns match the **actual** changed paths.
2. Verify relevant `.cpp` translation units are present in the compilation database used by clang-tidy.
3. If a hook does not select a changed file, run its tool directly on that file and report the gap; propose a focused hook fix rather than claiming the check passed.
4. Never silently skip, disable, weaken, or bypass a hook to make a change pass. Any requested hook changes must be narrowly scoped and justified.

## Modern C++ Guidelines

Follow the C++ standard and extension settings configured by CMake for the target. Choose the simplest correct implementation with predictable performance and low maintenance cost. Use a language feature when it improves correctness, clarity, or measured performance.

### Initialization and Types

- Initialize variables at declaration in the narrowest practical scope. Default to `const` for values that stay unchanged. Use `constexpr` for compile-time constants and computations where appropriate.
- Prefer braces when initialization semantics are equivalent. Check overload resolution, especially for constructors accepting `std::initializer_list`. For example, `std::vector<int> values(10, 0)` creates ten zeros, while `std::vector<int> values{10, 0}` creates two elements with values 10 and 0.
- Use `auto` when the type is obvious or spelling it out adds little. Name the type explicitly when its width, signedness, or ownership matters to the reader.
- Use fixed-width integers for binary layouts and hardware fields. Use `std::size_t` for container sizes and indices where appropriate. Check representability before narrowing. Avoid unnecessary casts.

### Const correctness

- Use `const` for unchanged local values and by-value inputs in function definitions, including IDs, enums, and views. Omit top-level `const` from separate declarations. Keep pointee and reference qualifiers consistent across declarations and definitions.
- For read-only borrowing, prefer `const T&` or nullable `const T*`. Use `std::span<const T>` for read-only elements. Mark non-mutating member functions `const` when the contract permits it.
- Distinguish a fixed handle from a read-only object. Use `T* const` or `const auto&` bound to a smart pointer when only the handle must stay fixed. Use `const T* const` for a fixed read-only pointer. A local `const std::unique_ptr<T>` still permits mutation of `T`. Use `std::unique_ptr<const T>` or `std::shared_ptr<const T>` when ownership requires read-only access to the object.
- Prefer `constexpr` over `const` for values, lookup tables, and pure functions that can be evaluated at compile time. Use `if constexpr` for branches that depend only on template parameters.
- Pass a smart pointer only when ownership or reseating matters. Keep ownership transfers, move sources, mutable outputs, and values consumed by APIs such as `llvm::Expected::takeError()` mutable. Avoid top-level `const` on value returns and qualifiers that prevent moves or force copies.

### Memory and Ownership

- Use RAII and prefer values. Use smart pointers when dynamic ownership is necessary. Prefer unique ownership unless the resource genuinely needs shared lifetime.
- Pass inexpensive scalars by value and expensive read-only objects by `const&`. Use `std::span`, `std::string_view`, `llvm::ArrayRef`, or `llvm::StringRef` for borrowed data only when the backing storage stays valid for every use. Own data that must outlive its source.
- Favor contiguous storage for sequential access. Avoid unnecessary heap allocations, container copies, and temporaries. Reserve known sizes and consider LLVM `SmallVector` or `SmallString` when typical sizes justify inline storage.
- Follow the Rule of Zero where practical. Preserve copy elision and implicit moves when returning local values.

### Functions and Abstractions

- Prefer free functions for stateless operations, structs for plain data, and classes when encapsulation protects an invariant. Favor composition and explicit inputs and outputs. Avoid hidden global state and mutable singletons.
- Use templates and concepts for genuine reuse or compile-time guarantees. Keep constraints and compiler diagnostics understandable. Avoid speculative generalization, redundant wrappers, and needless metaprogramming.
- Use `[[nodiscard]]` when ignoring a result is likely to be a bug. Use `noexcept` only for meaningful, valid non-throwing guarantees.
- Propagate recoverable failures explicitly with `llvm::Expected<T>`, `llvm::Error`, or the established local convention. Avoid silent fallbacks, assertions for recoverable input errors, and exceptions crossing LLVM/Clang boundaries.
- Avoid unnecessary virtual dispatch, type erasure, and indirect calls in performance-critical paths.

### Control Flow and Performance

- Prefer straightforward control flow and range-based loops when indices are unnecessary. Use standard algorithms or ranges when they express the operation clearly and keep costs predictable.
- Hoist invariant computations out of hot loops. Avoid repeated validation of established invariants, path canonicalization, regex compilation, filesystem scans, process launches, and string rebuilding per argument or AST node.
- When measuring time, read `std::chrono::steady_clock` between two `std::atomic_thread_fence(std::memory_order_seq_cst)` calls at both ends of the measured region. On a device, also wait for outstanding coprocessor work before reading the clock.
- Consider access patterns, cache locality, branch predictability, and vectorization. Justify manual SIMD, forced inlining, branch prediction hints, and similar optimizations with a specific bottleneck and evidence.

### Code Quality

- Prefer standard library facilities unless project requirements justify an alternative. Include required headers directly. Prefer typed constructs over macros.
- Name constants with domain meaning. Avoid unnecessary aliases, excessive namespace nesting, and unrelated refactoring or style changes.
- Limit code comments to public interfaces. Explain non-obvious invariants, hardware constraints, and performance tradeoffs that affect callers. Keep internal rationale in project documentation or the PR description.
- Avoid introducing runtime dependencies, shell commands, Python helpers, or device requirements into the C++ analysis path without a demonstrated need.

### Style Examples

| Prefer                                                  | Avoid                                    |
| ------------------------------------------------------- | ---------------------------------------- |
| `int count{0};`                                         | `int count = 0;` when equivalent         |
| `for (std::size_t i{0}; i < size; ++i)`                 | `for (std::size_t i = 0; i < size; ++i)` |
| `const auto size{data.size()};`                         | Mutable locals that never change         |
| `constexpr std::size_t kAlignment{64};`                 | Repeated unexplained alignment literals  |
| `nullptr`                                               | `NULL`                                   |
| `using Address = std::uint64_t;`                        | `typedef std::uint64_t Address;`         |
| `static_cast<std::uint32_t>(value)` after a range check | `(std::uint32_t)value`                   |
| `return result;` for an eligible local                  | `return std::move(result);`              |
| `std::span<const T>` for borrowed contiguous input      | Copying a container just to read it      |
| `enum class`                                            | Unscoped enums without a specific need   |

## Naming, organization, and documentation

Follow Google C++ naming conventions unless a consistent local API requires otherwise:

- Types, classes, structs, concepts: `PascalCase` (`SfpiCommandTranslator`, `CompilationContext`).
- Variables and parameters: descriptive `snake_case` (`compile_command`, `target_profile`), not cryptic abbreviations or generic `data`, `tmp`, `obj`, `res`.
- Private data members: trailing underscore (`sfpi_root_`).
- Compile-time constants: `kPascalCase` (`kWormholeTargetTriple`).
- Functions and methods: Google's `PascalCase` convention for new APIs where compatible with surrounding code; preserve established external/LLVM API names and local conventions instead of performing unrelated renames.
- Namespaces: short, lowercase, descriptive (`tt::lint`). Macros: `UPPER_SNAKE_CASE` only when a macro is actually necessary.

Choose names that communicate **domain meaning**, e.g. `original_command`, `translated_command`, `kernel_role`, `compiler_root`, `include_directory`, `translation_error`; distinguish source path, working directory, output path, and generated wrapper explicitly. Avoid misleading names and unnecessary abbreviations.

Prefer cohesive translation units, small functions with one responsibility, narrow public APIs, and implementation details in `.cpp`/anonymous namespaces.

Keep headers self-contained. Use `#pragma once` as expected by this repository's clang-tidy configuration. Prefer forward declarations where they reduce costly includes without breaking correctness. Do not mass-reorder includes: `.clang-format` explicitly sets `SortIncludes: false`.

## Compiler-tooling correctness rules

- Keep the **original SFPI GCC command** intact as the source of truth. Translation must produce a separate result; never mutate the captured input in place.
- Preserve the actual JIT translation unit (`trisck.cc`), generated wrappers, working directory, include order, kernel-specific `-D` definitions, thread role, and compile-time configuration. Do not replace the real TU with a bare kernel `.cpp` merely to simplify parsing.
- Treat **each distinct JIT compilation context** as an independent unit. Multiple kernels/variants/roles may share the same `trisck.cc` path. Never deduplicate solely by source filename or casually discard compile-time variants.
- Start with verified Wormhole targets (`tt-wh`, `tt-wh-tensix`) and a pinned toolchain profile. Reject unsupported CPUs, unrecognized semantic flags, incompatible SFPI versions, and missing generated files with actionable diagnostics; do not silently guess.
- Keep compilation command translation separate from **SFPI header compatibility** and from AST/CFG checks. Compatibility patches must be explicit, isolated, version-checked, and covered by regression tests.
- In particular, **do not assume that the `explicit vInt(vMag)` workaround is semantically neutral**: it may change overload resolution. Do not silently apply it or claim equivalence to SFPI GCC without evidence.
- Validate semantic fidelity where it matters for LLK analysis: target/ABI, preprocessing branches, integer types and constant expressions, resolved LLK calls, overloads, template arguments, and thread-specific code.
- Use Clang's C++ LibTooling/AST APIs directly for analysis. Do not parse human-readable `-ast-dump` output to implement rules. `ArgumentsAdjuster` is an optional integration adapter, **not** the core translator interface.
- Keep future architecture expansion behind a small target/toolchain policy boundary; do not implement Blackhole, Quasar, plugins, or speculative rule engines in a Wormhole-only change.

## Validation workflow — required for every code change

1. **Inspect the diff and scope.** Confirm that only intended files changed; do not modify vendored `tt-metal`, SFPI SDK files, generated JIT caches, or unrelated code.

2. **Format with the project's formatter.** Use the pinned `clang-format` from `.venv/bin/clang-format` when available, with `--style=file`. Check changed C++ files explicitly if the pre-commit path filter does not match them. Do not run a whole-tree rewrite.

3. **Run pre-commit hooks.** Run `pre-commit run --files <changed-files...>` for the files touched (or `pre-commit run` on staged files). Hooks can reformat Python, CMake, and Markdown in place; inspect the diff again afterward. Ensure the environment and `.venv` hook executables exist before claiming success.

4. **Configure and build** using the actual project CMake setup. For a frontend-only build, the expected starting point is:

   ```bash
   cmake -S . -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DBUILD_KERNELS=OFF
   cmake --build build -j
   ```

5. **Run clang-tidy** on every relevant changed C++ translation unit included in `build/compile_commands.json`, using the repository `.clang-tidy`, the correct `-p build`, and `--warnings-as-errors='*'`. Do not claim headers were checked merely because a standalone header was passed to clang-tidy; ensure their including TU was analyzed.

6. **Run tests** relevant to the change (`ctest --test-dir build --output-on-failure` when tests are configured), plus focused translator tests and any available Wormhole JIT/AST integration fixture.

7. **Inspect the final diff** for accidental allocations, copies, dangling views, unclear names, widened APIs, hidden semantic changes, missing error cases, and unrelated formatting churn.

When a tool is unavailable (e.g. no SFPI GCC, Clang 20, build directory, compilation database, or hooks environment), **do not claim it passed**. State precisely what ran, what was blocked, and how to reproduce the missing check. Never manufacture test output.

### Typical direct checks for a changed C++ file

Use these as examples, adjusting paths to the files that really exist:

```bash
.venv/bin/clang-format --style=file --dry-run --Werror tt_kernel_lint/src/ttkl/translator.cpp
.venv/bin/clang-tidy -p build --config-file=.clang-tidy \
  --warnings-as-errors='*' tt_kernel_lint/src/ttkl/translator.cpp
```

The repository's pinned formatter takes precedence over any Google formatting defaults. Do not substitute `clang-format -style=Google`.

## Tests and review expectations

- Cover each translation rule with positive and negative cases, reusing existing tests where possible. Check the input command, exactly which arguments are preserved, removed, or added, and explicit failure behavior.
- Cover option/value boundaries, quoted or spaced macro arguments, duplicate source paths with distinct compile variants, missing files, unknown CPU/flags, and SFPI toolchain version mismatch.
- When changing compiler semantics, add an executable Wormhole regression test if the toolchains are available; compare relevant GCC and Clang preprocessing/type/callee behavior rather than checking only that Clang exits with zero.
- Keep fixtures small, deterministic, and reproducible. Do not commit machine-specific absolute paths, downloaded SDKs, generated headers, large logs, or binaries.
- Review for correctness first, then performance and readability. Prefer a clear O(n) pass over repeated rescans, but require evidence before adding complex optimizations.
- Before reporting completion, summarize: files changed, architectural rationale, tests/hook/formatter/tidy results, any checks not run, and remaining semantic risks.

## Agent operating rules

- Read surrounding implementation and configuration before making edits. Respect existing APIs and do not redesign unrelated parts of the repository.
- Implement the smallest complete change; avoid speculative abstractions and unnecessary dependencies.
- Do not weaken `.clang-tidy`, `.clang-format`, pre-commit hooks, tests, or warnings to hide a problem.
- Never add `NOLINT`, `NOLINTNEXTLINE`, `clang-format off`, or blanket warning suppressions without a documented, narrowly scoped reason.
- Do not commit, push, amend history, or edit third-party/submodule files unless explicitly requested.
- Make assumptions, compatibility limitations, and unverified GCC↔Clang equivalence visible in the final report.
