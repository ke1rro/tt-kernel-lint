# Wormhole pytest captures

On 2026-12-20, all three upstream cases passed on Wormhole B0. All 21 compute contexts compiled and were analyzed. The checker reported **8 definite and 10 possible violations**. Eight reports are false positives from missing initialization modeling or infeasible paths. Eight more are consistent with an overly strict unary broadcast rule on this revision. The remaining two flag real omissions under the checker's exit policy. No hardware defect was established.

The checker was built in Release mode at `f1d2406` with Clang/LLVM 20.1.8. The generated rules matched `specs/api_spec.yaml`. The host bindings, kernel sources and runtime came from a separate clean [TT-Metal checkout at 07fac6de536](https://github.com/tenstorrent/tt-metal/tree/07fac6de536ed428e55db2a700812086bc763ba0). The preinstalled TTNN used an older revision. All TRISC commands used SFPI 7.90.0 build 1068 and `-mcpu=tt-wh-tensix`.

## Replay

From the repository root, run both built tools against saved captures without opening a device. With no arguments, the script checks every local pytest capture containing compiler commands, including repeated variants across captures.

```bash
./check_kernels.sh
./check_kernels.sh --kernel compute_pool_2d --role unpack
./check_kernels.sh "$log" --kernel compute_pool_2d/9883374133586638185
```

For the last example, set `log` to one capture's log path and use a variant printed by the first command. The script runs `tt-kernel-lint` for translation and parsing, then `tt-init-check` for initialization findings. It clears host include-path overrides and saves each tool's output in the printed replay directory. Exit 0 means clean, 1 means findings, and 2 means a tool failed or no contexts matched. The script distinguishes findings from failures using the current diagnostic text because the checker returns 1 for both.

## Capture new cases

Use a Python environment with TTNN's test dependencies, build TTNN and install SFPI in the chosen checkout. The script defaults to the repository's `tt-metal` submodule. To use a separate checkout, export `TTKL_METAL_ROOT` pointing to it. Run from the lint repository root.

```bash
module=tests/ttnn/unit_tests/operations/pool/test_maxpool2d.py
./capture_pytest.sh --collect-only "$module"
./capture_pytest.sh "${module}::test_max_pool2d_height_shard[in_dtype=DataType.BFLOAT16-input_spec=[1, 128, 150, 150, 2, 2, 2, 2, 0, 0, 1, 1, False]]"
```

After verifying maxpool, repeat collection and capture for the other two cases.

```bash
module=tests/ttnn/unit_tests/operations/fused/test_layer_norm.py
./capture_pytest.sh --collect-only "$module"
./capture_pytest.sh "${module}::test_large_layer_norm_with_weight_bias_and_residual_input[dtype=torch.float32-use_welford=False-h=1001-w=4083]"
module=tests/ttnn/unit_tests/operations/matmul/test_matmul.py
./capture_pytest.sh --collect-only "$module"
./capture_pytest.sh "${module}::test_matmul_1d_tiny_tile[transpose_tile=False-in1_dtype=DataType.BFLOAT16-out_sharded=True-in0_sharded=True-tile_w=32-tile_h=32-grid_size=(8, 4)-has_bias=True-n=1024-k=1024-m=128]"
```

Set `log` to the printed capture path. Keep its sibling cache, original checkout and SDK at their original paths. The log references absolute paths. Each run saves the node ID and revision in its own ignored directory under `tt-kernel-lint-captures/`. Use the exact name and variant from `FULL_KERNEL_NAME` for individual checks. Variant IDs may change on another host.

```bash
./build/tt-init-check --input-log "$log"
./build/tt-init-check --input-log "$log" --kernel compute_pool_2d/9883374133586638185 --role unpack
```

The checker returns 1 for findings and for analysis errors. Inspect stdout for violations and stderr for errors. All three full runs returned 1 with findings only. Clang warned about ignored SFPI attributes, aggregate initialization and a loop increment in `llk_math_matmul.h`. Successful analysis does not establish GCC and Clang semantic equivalence.

## Measurements

Each row includes all compute kernels in that capture. The JIT reported zero cache hits. The 49 logged compiler commands included 28 outside the compute filter. The 21 matching commands used `trisck.cc` with distinct role-specific wrappers, generated defines and descriptors. Repeated dispatch contexts were retained across captures.

| Case       | Hardware pytest | Compute analyzed / failed | Definite | Possible | Checker seconds | Peak RSS KiB |
| ---------- | --------------- | ------------------------- | -------- | -------- | --------------- | ------------ |
| Maxpool    | Passed, 9.07 s  | 6 / 0                     | 2        | 0        | 4.616           | 120168       |
| Layer norm | Passed, 10.10 s | 9 / 0                     | 6        | 8        | 7.945           | 141720       |
| Matmul     | Passed, 7.75 s  | 6 / 0                     | 0        | 2        | 4.361           | 119228       |

The following cells give wall seconds / peak RSS in KiB for a separate checker process per role. Each process analyzed one command. Times use a monotonic clock around process execution and Linux `wait4` for peak RSS. Each measurement is a single serial run including startup. The full-log runs above preceded the filtered runs.

| Case       | Kernel / variant                                                       | Unpack         | Math           | Pack           |
| ---------- | ---------------------------------------------------------------------- | -------------- | -------------- | -------------- |
| Maxpool    | `compute_pool_2d/9883374133586638185`                                  | 0.822 / 113664 | 1.036 / 120576 | 0.955 / 117504 |
| Maxpool    | `cq_dispatch_subordinate_compute/3210703556571416093`                  | 0.731 / 113664 | 1.002 / 117504 | 0.499 / 105216 |
| Layer norm | `layernorm_large_tensor/918289098839377089`                            | 1.197 / 130560 | 1.642 / 141312 | 1.313 / 131328 |
| Layer norm | `fill_pad_compute/967070750106224961`                                  | 0.795 / 115968 | 0.779 / 116736 | 0.690 / 114432 |
| Layer norm | `cq_dispatch_subordinate_compute/3210703556571416093`                  | 0.746 / 112896 | 0.997 / 119808 | 0.505 / 105984 |
| Matmul     | `bmm_large_block_zm_fused_bias_activation_metal2/12429965712156307631` | 0.838 / 117504 | 0.857 / 119040 | 0.827 / 117504 |
| Matmul     | `cq_dispatch_subordinate_compute/3210703556571416093`                  | 0.747 / 112896 | 1.003 / 119040 | 0.504 / 105216 |

## Diagnostic review

Source lines refer to the pinned revision. No dispatch or fill-pad role produced a finding. Dispatch calls profiler and telemetry helpers outside the modeled pairing checks. A clean result gives no assurance about those helpers.

### Maxpool

Unpack and pack each reported one definite violation at `compute_pool_2d.cpp:265`. Math was clean. Compile-time argument 14 is zero, selecting row-major output. The initializations at lines 113 and 115 run before the loops. Only the tiled branch at line 186 reaches the cleanup at lines 211 and 213. The YAML entries for `tilizeA_B_reduce_init` and `pack_untilize_dest_init` mark unpack and pack dirty respectively. `ApiFactSchema::ExitGuards` rejects both states.

These are genuine missing pairs under that policy. Wormhole `llk_unpack_tilize.h:591` restores unpack configuration and counters. Although the low-level pack teardown is empty, `api/compute/pack_untilize.h:361–374` restores default pack offsets, format and initialization. The LLK headers recommend pairing, while the pack API specifically describes cleanup before another operation. Whether either omission affects a subsequent kernel remains unresolved.

### Layer norm

Unpack and math each reported three definite and four possible violations. Pack was clean.

- **Six definite false positives.** The rejected add, subtract and multiply broadcasts at `ttnn/cpp/ttnn/kernel_lib/eltwise/core/chain.inl:1465–1469` have matching initialization. The chain invokes the element initializer and uses `llk_math_eltwise_binary_init` and `llk_unpack_AB_init` directly at lines 1412–1419. Compare the corresponding wrappers in `api/compute/bcast.h:359–455`. The YAML recognizes the wrapper states required by the three `*_tiles_bcast` rules but lacks transitions for the direct LLK calls.
- **Eight possible reports from one dirty-state rule.** The column broadcast at `layernorm_large_tensor.cpp:395` reaches `broadcast/bcast.inl:84` without a matching `unary_bcast_uninit`. Both roles propagate this state to `reduce_init` at `numeric.h:82`, `mul_init` and `add_reuse_dest_init` at `chain.inl:1400,1571`, and exit at line 501. The generated width is 128 tiles with a block size of 4, so the final block loop cannot be skipped. Direct binary initialization is missing from the model there as well. More fundamentally, both teardown paths called by `api/compute/bcast.h:122` have empty bodies on this target (`llk_unpack_A.h:422` and `llk_math_eltwise_unary_datacopy.h:512`). These look like false positives for persistent hardware state. The explicit pairing rule still applies in the current spec, and the LLK wrappers also contain sanitizer hooks.

### Matmul

The 1D multicast factory selected the Metal 2.0 source at `matmul_multicore_reuse_mcast_1d_program_factory.cpp:4547`. The requested unsuffixed kernel belongs to a different factory path. The selected case uses bias and no global circular buffer or gather mode. See `matmul_device_operation.cpp:2564–2577`.

Unpack and math each reported one possible violation at `matmul_block` line 460. Pack was clean. Both are false positives. The YAML requires the state established by `matmul_block_init` at line 320, which configures both roles in `api/compute/matmul.h:208–220`. The rejected `add_bcast_rows` state comes from line 605 after the inner loop. The generated `kernel_args_generated.h` sets batch, height block count and width block count to 1. No outer iteration can carry that state back to line 460. The reinitialization at lines 724–734 is compiled out for precisely this case.
