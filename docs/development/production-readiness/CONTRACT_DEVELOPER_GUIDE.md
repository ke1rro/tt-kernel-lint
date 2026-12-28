# Contract developer guide

This guide shows how to teach `tt-kernel-lint` about LLK functions, how to test that, and how to read the answers. No step needs a change to the solver.

The tool attaches **hooks** to TT-Metal headers in memory while Clang parses a kernel. A hook states what a function needs or changes. The analyzer follows the hooks along every path of the thread. For everything without a hook it reads the Tensix instructions themselves. The rules behind the hooks are in [rules.hpp](../../../tt_kernel_lint/include/ttkl/contract/rules.hpp).

| What you want to change                              | File                                                   |
| ---------------------------------------------------- | ------------------------------------------------------ |
| what an LLK function needs or changes                | `specs/contracts/llk_contracts.yaml`                   |
| which hooks exist                                    | `tt_kernel_lint/device/sanitizer_api.h`                |
| what an instruction reads and writes                 | `tt_kernel_lint/src/ttkl/contract/hardware_effect.cpp` |
| kernels with known answers                           | `tests/contract/kernels/`, `tests/contract/cases/`     |
| differences between the tool and the labels, and why | `tests/contract/exceptions.json`                       |

## Setup

```bash
python3 scripts/environment/setup.py --check
export TTKL_SFPI_ROOT=/path/to/sfpi TTKL_TT_METAL_ROOT=/path/to/tt-metal
cmake -S . -B build -G Ninja -DBUILD_KERNELS=OFF && cmake --build build -j 16
```

CTest skips the labelled kernels when one of the two variables is missing.

The built-in contracts are compiled into the tool. To try a change without a build, put it in a file of its own and pass `--contracts FILE`. The tool adds the file to the built-in contracts.

## 1. Add a contract for an LLK function

### Tiles that a function uses

`llk_unpack_AB_sub_bcast_col_custom` in `sdpa` had no contract, so the tool reported the gap `unstated-buffer-use`. The implementation loads one tile of operand B and `ct_dim` tiles of operand A:

```yaml
statements:
  - header: experimental/llk_unpack_AB_sub_bcast_col_custom_api.h
    function: llk_unpack_AB_sub_bcast_col_custom
    hooks:
      - >-
        window_cover<ReadableTiles>(operandA, tile_index_a + ct_dim)
      - >-
        window_use<ReadableTiles>(operandB, tile_index_b)
```

- `header` is the path below an include directory of the kernel. The function must be defined there as `inline` or `ALWI`.
- Hooks run at the start of the function. They can use its parameters, its template parameters, functions, arrays, and names with a namespace such as `math::src_zero_flag_srca_fmt`. A misspelled parameter is an error.
- If the header changes and the function disappears, the tool stops with an error instead of skipping the contract.
- `unsupported()` in a function with other hooks marks no gap. If nobody knows which value an operation needs, state the field with `any_number`, as `copies_tiles` does. The answer is then `undecided`.

Read the implementation before you write the contract. The comment above a function is not evidence.

### Configuration that an operation needs

`tilizeA_B_*` is an operation that the published headers mark as unsupported. Three parts describe it.

1. `declarations` adds the C++ type of the operation with its fields. `Hoistable::No` means that it must be uninitialized before another operation is initialized.

   ```yaml
   declarations:
     - |-
       struct OperationUnpackTilizeAB : Operation<Exu::Unpack, Hoistable::No> {
           template <typename T>
           using Field = StateField<OperationUnpackTilizeAB, T>;
           struct BlockCtDim : Field<std::uint32_t> {};
           struct NarrowTile : Field<bool> {};
           struct ZeroA : Field<bool> {};
           using Struct = StateStruct<OperationUnpackTilizeAB, BlockCtDim, NarrowTile, ZeroA>;
       };
   ```

2. `statements` gives `init`, `execute` and `uninit` hooks to the functions. `replaces_unsupported: true` removes the published `SAN_HOOK(unsupported())`.

   ```yaml
   - header: llk_unpack_tilize_api.h
     function: llk_unpack_tilizeA_B_uninit
     replaces_unsupported: true
     hooks:
       - >-
         uninit<OperationUnpackTilizeAB>(
         StateVal<Operand<Exu::Unpack>::OutputFormatA>(unpack_dst_format[get_operand_id(operand)]))
   ```

3. `restored_at_startup` lists the operation if a kernel may end without the uninit. This needs evidence, because the default is the stricter rule.

4. `init_dependencies` says what the init takes from an operand field that its hook states. Without an entry it takes the whole value, and every later change of the field needs another init. An entry without `part` says that the init does not use the fields. With `part`, the init uses only what that field of the operation states:

   ```yaml
   init_dependencies:
     - operations: [OperationUnpackUnary]
       fields: [Unpack::InputFormatA, Unpack::OutputFormatA]
       part: Unpacks32Bit
       reason: The initialization uses the formats only to choose between two unpack programs.
   ```

   Each `init` and `execute` hook that states one of the fields must state the part, too. Otherwise the kernel does not compile. The `execute` hook must state the value of the field that it needs, or nothing checks the field any more (K37). An entry removes violations, so it needs evidence: compare the instructions and the configuration that the init issues for every format, on both architectures and with a 16-bit and a 32-bit destination register. [init-formats.json](evidence/init-formats.json) is an example.

The values of the operation itself (`BlockCtDim`) are compared between `init` and `execute`. Values of an operand (`Operand<Exu::Unpack>::…`) are compared with what the last `configure` or `reconfigure` stated.

### Tiles that math code writes

The packer has to know whether a tile of the destination register is a full tile or the result of a reduction, because a reduction needs edge masks. The pack thread does not compile the code inside `MATH(...)`. The tool therefore replaces the empty macro of the pack thread with a marker that says that math code runs here.

Without a description, such code may have written any tile, and a later pack under edge masks is `undecided`. The section `dest_effects` describes the functions of the compute API:

```yaml
dest_effects:
  - reason: Computes each datum from the datums at the same place of its inputs.
    hook: dest_combines_tiles(idst_out, idst_in0, idst_in1)
    functions: [atan2_binary_tile, div_binary_tile]
  - reason: Configures units, moves pointers or waits.
    functions: ["*init*", "*reconfig*", "tile_regs_*"]
```

| Hook                                          | Use it if the function                                                                |
| --------------------------------------------- | ------------------------------------------------------------------------------------- |
| `dest_receives_tiles(first, count)`           | writes every datum of these tiles                                                     |
| `dest_receives_reduction(first, count, mask)` | leaves a reduction. `mask` is 1 for a row, 2 for a column and 3 for a scalar          |
| `dest_combines_tiles(to, from...)`            | computes each datum of `to` from the datums at the same place of the tiles `from`     |
| none                                          | writes no tile, or states the result in another way. The entry only removes the doubt |

- The entry applies to every inline function of the compute API with a matching name. The first matching entry counts.
- A name that matches no function is an error, and so is a hook that uses a parameter which one of the functions does not have.
- Only functions whose result has the same layout as their input may use `dest_combines_tiles`. A sort or a transpose moves datums, so leave it out.

### Tiles that SFPU code reaches

No contract is needed for this. The library passes the first tile to `_llk_math_eltwise_sfpu_start_`, and the analyzer reads the address of each SFPU load and store after it. An address that is one tile further on counts as a use of the next tile. The analyzer does not follow the address counter, so it sees the first tile that an instruction can reach, not the last one.

### Hooks

| Hook                                                    | Meaning                                                          |
| ------------------------------------------------------- | ---------------------------------------------------------------- |
| `configure(StateVal<Field>(value)…)`                    | programs operand fields from scratch, and starts the unit        |
| `reconfigure(StateVal<Field>(value)…)`                  | changes operand fields                                           |
| `init<Op>(…)`, `execute<Op>(…)`, `uninit<Op>(…)`        | life of an operation                                             |
| `window_open<W>(instance, count)`                       | waits for or reserves `count` items. Repeating it adds nothing   |
| `window_use<W>(instance, index)`                        | uses item `index`                                                |
| `window_cover<W>(instance, count)`                      | uses the first `count` items                                     |
| `window_close<W>(instance, count)`, `window_drop<W>(…)` | gives `count` items or all items back                            |
| `window_set<W>(instance, count)`                        | states how many items are held now                               |
| `window_base<W>(instance, index)`                       | SFPU addresses in the calling function count from item `index`   |
| `keeps<Field, …>()`                                     | programs these fields, but restores them before they matter      |
| `unsupported()`                                         | no contract. The instructions decide which state becomes unknown |

`W` is `ReadableTiles`, `WritableTiles`, `DestSection` or `UnmatchedSection`.

A contract must mention every field whose registers the function programs. The tool compares the writes of the function with its hooks. If the function programs a register of a field that no hook mentions, the field counts as unknown afterwards, and later operations that need it are `undecided`. The note of the finding names the write.

- State the new value with `reconfigure`, `init` or `configure`.
- Use `keeps` only if the function writes the old value back, or if an `init` changes the field and its `uninit` restores it. The tool does not check this claim, so read the implementation.
- The comparison needs the address of the register. A write whose address is computed at run time is trusted to match the hooks.

### Values in shared SFPU registers

SFPU constants, SFPLOADMACRO templates, replay slots, data registers and address modes are shared by all operations of the thread. The analyzer finds loads and reads in the instructions. A contract only has to say which functions belong together. For a pair `NAME_init` and `NAME` of the compute API this is automatic. Other groups need a name:

```yaml
operations:
  - name: ema
    functions: [ema_init, ema_clear_previous_output, ema_tile]
```

Functions that only call functions of another operation must not form a group of their own, because the outermost group owns what is loaded. Otherwise the init of one of them does not fit the inner function if a kernel calls that directly. An entry with `delegates: true` takes them out of the automatic pairs:

```yaml
operations:
  - name: matmul_block
    functions: [matmul_block_init, matmul_block, matmul_block_math_dynamic_throttle]
    delegates: true
```

## 2. Correct a contract

- **A hook that the tool adds:** edit its entry under `statements`.

- **A hook or an assertion of the published header:** add an entry under `repairs`. It replaces exact text, and `count` is the number of places. If the text no longer occurs that often, the tool stops with an error, so an update of TT-Metal cannot silently disable a repair. Do not use `//` comments in the new text: surplus lines are joined, so that the tool reports the line numbers of the published header.

  ```yaml
  repairs:
    - header: llk_math_reduce_api.h
      reason: _llk_math_reduce_uninit_ is empty, so a kernel may also call the function when no reduction is active.
      count: 1
      published: |-
        SAN_HOOK(uninit<OperationFpuReduce>());
      repaired: |-
        SAN_HOOK(if (reduction_is_active) uninit<OperationFpuReduce>());
            llk::san::reduction_is_active = false;
  ```

- **A wrong entry under `independent`:** this list names registers that no operation takes over from another one. A wrong entry hides defects. The flag `ALU_ACC_CTRL_Zero_Flag_disabled_src` was on it by mistake, and the tool missed that a reconfiguration after `copy_init` drops the sign of -0.0. Move such a register to `fields` and state its value with hooks. If the reason is that the library restores the register in time, add `only_in_library: true`. A write in the code of the kernel is then still reported.

Add a kernel that shows the wrong answer first. Then change the contract.

## 3. Add semantics of one architecture

Every entry accepts `architectures: [wormhole]` or `architectures: [blackhole]`. Without it, the entry applies to both.

```yaml
restored_at_startup:
  - operations: [OperationFpuFastTilizeWh]
    architectures: [blackhole]
    reason: The initialization changes no register that the cleanup restores.
```

Two entries for the same function, one for each architecture, are fine. `llk_unpack_tilizeA_B` is an example.

Register addresses do not belong in the contracts. `fields` and `independent` use the names of `cfg_defines.h`, and the tool reads the addresses from the headers of the kernel's architecture.

```yaml
fields:
  - field: Fpu::KeepsZeroSign
    registers:
      - {name: ALU_ACC_CTRL_Zero_Flag_disabled_src}
```

An operand field with such an entry becomes unknown when an instruction without a contract writes one of its bits.

## 4. Add the footprint of an instruction

`kInstructions` in `hardware_effect.cpp` has one row for each opcode. `Effect` selects how the word is decoded, and `Operands` describes the registers of SFPU instructions. [HARDWARE_EFFECTS.md](HARDWARE_EFFECTS.md) lists the sources.

1. Find the instruction in the ISA documentation of the architecture, and in `ckernel_ops.h`. If they disagree, write it down in HARDWARE_EFFECTS.md.

2. Change the row. Use `kAnywhere` if the effect is not clear. Never use `kVolatile` for an instruction that keeps state.

3. Add the encoded word to `tests/cpp/contract/tt_metal_instructions.hpp`. Compile the macro of `ckernel_ops.h` to get it, and do not compute it by hand.

4. Add the expected effect to `tests/cpp/contract/hardware_effect_test.cpp`. This row says that `SFPSTORE` reads a constant and uses address mode 7 on Wormhole:

   ```cpp
   {"TT_OP_SFPSTORE(11, 0, 3, 0)", "read sfpu[11]; read mode[7]"},
   ```

The test `ClassifiesExactlyTheOpcodesOfTtMetal` fails if TT-Metal has an opcode without a row. The test `KeepsWhatAPartiallyKnownWordDetermines` covers words of which only some bits are known.

## 5. Add tests for right and wrong kernels

Write the right kernel to `tests/contract/kernels/NAME.cpp`. Derive the wrong one from it by an edit, so that both differ in one thing only. This is the entry in `cases.json` for a missing `tile_regs_release`:

```json
"two_sections": {
 "file": "two_sections.cpp",
 "labels": {},
 "evidence": "evidence/two-sections.json: both simulators give both tiles in every launch."
},
"two_sections_one_release": {
 "file": "two_sections.cpp",
 "edits": [
  ["    tile_regs_release();\n\n    tile_regs_acquire();\n",
   "\n    tile_regs_acquire();\n"]
 ],
 "labels": {"pack": "violated"},
 "evidence": "evidence/two-sections.json: on both simulators the second output tile repeats the first."
}
```

- A label says what is true, not what the tool answers. Take it from a simulator, a card or the implementation, and say so in `evidence`.
- Threads without a label are right.
- If the tool cannot give the true answer, keep the label and add an entry with a reason to `exceptions.json`. The test also fails when an exception is no longer needed.
- A kernel that is right although it looks wrong is as useful as a wrong one. `two_sections_packed_twice` is an example.

```bash
python3 tests/contract/run_cases.py --backend contract --executable build/tt-kernel-lint \
  --arch wh --arch bh --only two_sections --jobs 8
ctest --test-dir build -j 16 --output-on-failure
```

`--keep DIR` keeps the generated logs, so that you can run the tool on one kernel by hand.

Then run the fuzzers. The first one compares the solver with an independent interpreter, the second one mutates and generates kernels:

```bash
build/tests/ttkl_contract_fuzz --seeds=2000 --first=1 --jobs=16
python3 tests/contract/fuzz/fuzz.py --help
```

A rule about data formats has too many cases for examples: five reviews in a row found an error in one. Two programs check these rules for every pair of formats, on both architectures. Run them after each change to `reads_sources`, `reduces_tile`, `copies_tiles`, `clears_other_source`, `program_format` or `init_dependencies`. With 80 jobs they need about 15 minutes together, and `source_formats.py --step 8` gives a first answer after a few minutes. They end with 1 if an answer is wrong. The oracle of `source_formats.py` is a model of the instructions. If you add an operation, add the instruction that it issues, not the rule that you wrote:

```bash
python3 tests/contract/fuzz/source_formats.py --executable build/tt-kernel-lint --jobs 32
python3 tests/contract/fuzz/copy_formats.py --executable build/tt-kernel-lint --jobs 32
```

If TT-Metal and `ttsim` are installed, `simulate_formats.py` compares the oracle itself with a simulated chip. Do this if you change the oracle, because an error in it hides the same error in the rule.

Some tiles are wrong whatever the kernel configures, for example an addition of Int32 tiles. State this with a field that is always false, such as `Fpu::ComputesWithUInt16Or32Bits`. `_llk_math_hw_configure_` sets it once, and the operation demands `true`. The name of the field then explains the violation. Give such a field `registers: []`.

A hook is a list of statements with plain `if`. The checker of the hooks refuses `else` and `if constexpr`. Write two hooks, or put the decision into a helper at the top of the file.

## 6. Check a real kernel

1. Run the program once with `TT_METAL_LOG_KERNELS_COMPILE_COMMANDS=1` and an empty kernel cache, and keep its output. The tool needs the generated files in the cache, so do not delete it.

2. Check all contexts of the log, or only one:

   ```bash
   build/tt-kernel-lint --input-log run.log
   build/tt-kernel-lint --input-log run.log --kernel reduce_hw --role pack
   build/tt-kernel-lint --input-log run.log --format=json > report.jsonl
   ```

3. Read the last line of each thread first. It has one verdict for each property.

A finding names the operation, the state it needs, the state it finds, and the places that established that state:

```text
add_compute.cpp:22:5: violation: OperationFpuEltwiseUnaryDatacopy needs KeepsZeroSign to be 1, but it is configured to 0 [operand-configuration]
```

Set the same `TT_METAL_*` variables as in production. A kernel compiled with `TT_METAL_DISABLE_SFPLOADMACRO=1` is another program than the one that runs without it.

## 7. Understand incomplete results

| Verdict              | Meaning                                                                                | Exit status           |
| -------------------- | -------------------------------------------------------------------------------------- | --------------------- |
| `satisfied`          | every requirement holds on every path, given the contracts                             | 0                     |
| `conditional`        | a requirement depends on data that the thread receives, for example a runtime argument | 3                     |
| `incomplete`         | some code that matters has no description                                              | 3                     |
| `undecided`          | everything is described, but the analysis cannot decide the requirement                | 3                     |
| `possible-violation` | a requirement fails on some path                                                       | 1, or 3 for a warning |
| `violation`          | a requirement fails in every state that reaches the place                              | 1, or 3 for a warning |

A context that cannot be analyzed ends with status 2. `satisfied` covers only the properties in the report. It says nothing about results, performance or the order of threads.

A gap says what is missing:

| Gap                      | Reason                                                                       | What to do                                                   |
| ------------------------ | ---------------------------------------------------------------------------- | ------------------------------------------------------------ |
| `no-contract`            | the function calls `unsupported()`, so its state and its tiles are not known | section 1                                                    |
| `unstated-buffer-use`    | the function addresses a buffer, but no hook says which tiles                | add `window_use` or `window_cover`                           |
| `uncovered-write`        | an instruction writes configuration that no contract describes               | add the register to `fields` or `independent`, with a reason |
| `unscoped-register-read` | SFPU code outside every known operation reads a shared register              | add a group to `operations`                                  |
| `undecoded-instruction`  | the word of the instruction is not known at compile time                     | often a value from a runtime argument. Check the caller      |
| `unknown-assembly`       | assembly other than `.ttinsn` and `sw`                                       | describe it in `state_access.cpp`                            |
| `untraced-store`         | a volatile store to an address that is not known                             | check the address computation                                |
| `opaque-call`            | a call that is not inlined, for example through a pointer                    | nothing is known after it                                    |
| `endless-kernel`         | no path reaches the end of the kernel, so what it leaves open is not checked | check one iteration with a loop that ends                    |
| `unbalanced-silent-zone` | `LLK_SAN_SILENT_ZONE` differs between paths                                  | fix the header                                               |

Do not remove a gap by declaring a register independent without evidence. An honest `incomplete` is better than a wrong `satisfied`.
