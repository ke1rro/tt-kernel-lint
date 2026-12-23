"""One small TTNN program per case, chosen for breadth of compute kernels.

usage: ttnn_cases.py --list | ttnn_cases.py CASE
A case prints {"case", "finite", "sum"} on success. Values are not checked against a
reference: the corpus needs kernels that compile and run, and it makes no claim about
numerical correctness."""

import json
import sys

import torch
import ttnn

T, R = ttnn.TILE_LAYOUT, ttnn.ROW_MAJOR_LAYOUT
BF16, BF8, F32, I32, U16, U32 = (
    ttnn.bfloat16,
    ttnn.bfloat8_b,
    ttnn.float32,
    ttnn.int32,
    ttnn.uint16,
    ttnn.uint32,
)
CASES = {}


def case(name):
    def register(function):
        CASES[name] = function
        return function

    return register


class Context:
    """Creates device tensors with reproducible contents."""

    def __init__(self, device):
        self.device = device
        torch.manual_seed(0)

    def tensor(self, *shape, dtype=BF16, layout=T, low=0.1, high=1.0):
        if dtype in (I32, U16, U32):
            values = torch.randint(1, 30, shape, dtype=torch.int32)
        else:
            values = torch.rand(shape) * (high - low) + low
        return ttnn.from_torch(values, dtype=dtype, layout=layout, device=self.device)


def binary_cases():
    broadcast = {
        "none": ((1, 1, 64, 64), (1, 1, 64, 64)),
        "row_b": ((1, 1, 64, 64), (1, 1, 1, 64)),
        "col_b": ((1, 1, 64, 64), (1, 1, 64, 1)),
        "scalar_b": ((1, 1, 64, 64), (1, 1, 1, 1)),
        "row_a": ((1, 1, 1, 64), (1, 1, 64, 64)),
        "col_a": ((1, 1, 64, 1), (1, 1, 64, 64)),
        "scalar_a": ((1, 1, 1, 1), (1, 1, 64, 64)),
        "row_a_col_b": ((1, 1, 1, 64), (1, 1, 64, 1)),
    }
    for operation in ("add", "subtract", "multiply"):
        for form, (left, right) in broadcast.items():
            CASES[f"{operation}_{form}"] = (
                lambda c, o=operation, a=left, b=right: getattr(ttnn, o)(
                    c.tensor(*a), c.tensor(*b)
                )
            )
    for operation in (
        "divide",
        "maximum",
        "logaddexp",
        "squared_difference",
        "gt",
        "logical_and",
        "pow",
        "atan2",
    ):
        CASES[operation] = lambda c, o=operation: getattr(ttnn, o)(
            c.tensor(1, 1, 64, 64), c.tensor(1, 1, 64, 64)
        )
    for name, dtype in (("f32", F32), ("i32", I32), ("bf8", BF8)):
        for form in ("none", "row_b", "col_b", "scalar_b"):
            left, right = broadcast[form]
            CASES[f"add_{name}_{form}"] = lambda c, d=dtype, a=left, b=right: ttnn.add(
                c.tensor(*a, dtype=d), c.tensor(*b, dtype=d)
            )
    CASES["multiply_i32"] = lambda c: ttnn.multiply(
        c.tensor(1, 1, 64, 64, dtype=I32), c.tensor(1, 1, 64, 64, dtype=I32)
    )
    CASES["add_mixed_bf16_bf8"] = lambda c: ttnn.add(
        c.tensor(1, 1, 64, 64), c.tensor(1, 1, 64, 64, dtype=BF8)
    )
    CASES["add_scalar_constant"] = lambda c: ttnn.add(c.tensor(1, 1, 64, 64), 2.0)
    CASES["add_activations"] = lambda c: ttnn.add(
        c.tensor(1, 1, 64, 64),
        c.tensor(1, 1, 64, 64),
        activations=[ttnn.UnaryWithParam(ttnn.UnaryOpType.RELU)],
        input_tensor_a_activations=[ttnn.UnaryWithParam(ttnn.UnaryOpType.EXP, 0.0)],
    )


def unary_cases():
    names = (
        "relu exp gelu sigmoid sqrt rsqrt tanh log silu recip sin erf abs neg square "
        "elu hardswish isfinite "
        "softplus mish i0 trunc sign logical_not tan acos hardtanh selu"
    ).split()
    for name in names:
        function = "reciprocal" if name == "recip" else name
        CASES[f"unary_{name}"] = lambda c, f=function: getattr(ttnn, f)(
            c.tensor(1, 1, 64, 64)
        )
    CASES["unary_exp_f32"] = lambda c: ttnn.exp(c.tensor(1, 1, 64, 64, dtype=F32))
    CASES["unary_relu_bf8"] = lambda c: ttnn.relu(c.tensor(1, 1, 64, 64, dtype=BF8))
    CASES["unary_chain"] = lambda c: ttnn.unary_chain(
        c.tensor(1, 1, 64, 64),
        [
            ttnn.UnaryWithParam(ttnn.UnaryOpType.RELU),
            ttnn.UnaryWithParam(ttnn.UnaryOpType.EXP, 0.0),
        ],
    )
    CASES["bitwise_not"] = lambda c: ttnn.bitwise_not(c.tensor(1, 1, 64, 64, dtype=I32))
    CASES["typecast_bf16_f32"] = lambda c: ttnn.typecast(c.tensor(1, 1, 64, 64), F32)
    CASES["typecast_bf16_i32"] = lambda c: ttnn.typecast(c.tensor(1, 1, 64, 64), I32)
    CASES["typecast_f32_bf8"] = lambda c: ttnn.typecast(
        c.tensor(1, 1, 64, 64, dtype=F32), BF8
    )
    CASES["typecast_u16_bf16"] = lambda c: ttnn.typecast(
        c.tensor(1, 1, 64, 64, dtype=U16), BF16
    )
    CASES["where"] = lambda c: ttnn.where(
        c.tensor(1, 1, 64, 64), c.tensor(1, 1, 64, 64), c.tensor(1, 1, 64, 64)
    )
    CASES["where_scalar"] = lambda c: ttnn.where(
        c.tensor(1, 1, 64, 64), c.tensor(1, 1, 64, 64), 1.0
    )
    CASES["addcmul"] = lambda c: ttnn.addcmul(
        c.tensor(1, 1, 64, 64),
        c.tensor(1, 1, 64, 64),
        c.tensor(1, 1, 64, 64),
        value=1.0,
    )
    CASES["lerp"] = lambda c: ttnn.lerp(
        c.tensor(1, 1, 64, 64), c.tensor(1, 1, 64, 64), 0.5
    )


def reduction_cases():
    for operation in ("sum", "mean", "max", "min", "std", "var"):
        for name, dims in (("w", -1), ("h", -2), ("hw", (-2, -1))):
            if operation not in ("std", "var") or name == "hw":
                CASES[f"{operation}_{name}"] = lambda c, o=operation, d=dims: getattr(
                    ttnn, o
                )(c.tensor(1, 1, 64, 64), dim=d, keepdim=True)
    CASES["sum_f32_w"] = lambda c: ttnn.sum(
        c.tensor(1, 1, 64, 64, dtype=F32), dim=-1, keepdim=True
    )
    CASES["max_i32_h"] = lambda c: ttnn.max(
        c.tensor(1, 1, 64, 64, dtype=I32), dim=-2, keepdim=True
    )
    CASES["prod_all"] = lambda c: ttnn.prod(c.tensor(1, 1, 64, 64, low=0.99))
    CASES["prod_dim"] = lambda c: ttnn.prod(c.tensor(1, 2, 64, 64), dim=1)
    CASES["cumsum"] = lambda c: ttnn.cumsum(c.tensor(1, 2, 64, 64), dim=1)
    CASES["cumprod"] = lambda c: ttnn.cumprod(c.tensor(1, 2, 64, 64), dim=1)
    CASES["ema"] = lambda c: ttnn.ema(c.tensor(1, 1, 64, 64), 0.25)
    CASES["topk"] = lambda c: ttnn.topk(c.tensor(1, 1, 32, 128), k=32, dim=-1)[0]
    CASES["sort"] = lambda c: ttnn.sort(c.tensor(1, 1, 32, 128), dim=-1)[0]
    CASES["accumulation_sum_nc"] = lambda c: ttnn.sum(
        c.tensor(2, 2, 64, 64), dim=(0, 1), keepdim=True
    )


def matrix_cases():
    CASES["matmul"] = lambda c: ttnn.matmul(
        c.tensor(1, 1, 64, 64), c.tensor(1, 1, 64, 64)
    )
    CASES["matmul_bf8"] = lambda c: ttnn.matmul(
        c.tensor(1, 1, 64, 64, dtype=BF8), c.tensor(1, 1, 64, 64, dtype=BF8)
    )
    CASES["matmul_f32"] = lambda c: ttnn.matmul(
        c.tensor(1, 1, 64, 64, dtype=F32),
        c.tensor(1, 1, 64, 64, dtype=F32),
        dtype=F32,
        compute_kernel_config=compute_config(c, fp32=True),
    )
    CASES["matmul_transpose_b"] = lambda c: ttnn.matmul(
        c.tensor(1, 1, 64, 64), c.tensor(1, 1, 64, 64), transpose_b=True
    )
    CASES["matmul_batched"] = lambda c: ttnn.matmul(
        c.tensor(1, 2, 64, 64), c.tensor(1, 2, 64, 64)
    )
    CASES["linear_bias_relu"] = lambda c: ttnn.linear(
        c.tensor(1, 1, 64, 64),
        c.tensor(1, 1, 64, 64),
        bias=c.tensor(1, 1, 1, 64),
        activation="relu",
        core_grid=ttnn.CoreGrid(y=1, x=2),
    )
    CASES["sdpa"] = lambda c: ttnn.transformer.scaled_dot_product_attention(
        c.tensor(1, 1, 64, 32),
        c.tensor(1, 1, 64, 32),
        c.tensor(1, 1, 64, 32),
        is_causal=True,
    )
    CASES["sdpa_f32"] = lambda c: ttnn.transformer.scaled_dot_product_attention(
        c.tensor(1, 1, 64, 32),
        c.tensor(1, 1, 64, 32),
        c.tensor(1, 1, 64, 32),
        is_causal=True,
        compute_kernel_config=compute_config(c, fp32=True),
    )
    CASES["conv2d"] = lambda c: convolution(c, None)
    CASES["conv2d_relu"] = lambda c: convolution(
        c, ttnn.UnaryWithParam(ttnn.UnaryOpType.RELU)
    )
    CASES["conv_transpose2d"] = lambda c: ttnn.conv_transpose2d(
        input_tensor=c.tensor(1, 1, 64, 32, layout=R),
        weight_tensor=host_tensor(32, 32, 2, 2),
        device=c.device,
        in_channels=32,
        out_channels=32,
        batch_size=1,
        input_height=8,
        input_width=8,
        kernel_size=(2, 2),
        stride=(2, 2),
        padding=(0, 0),
    )


def compute_config(context, fp32):
    return ttnn.init_device_compute_kernel_config(
        context.device.arch(),
        math_fidelity=ttnn.MathFidelity.HiFi4,
        fp32_dest_acc_en=fp32,
        packer_l1_acc=True,
    )


def host_tensor(*shape):
    return ttnn.from_torch(torch.rand(shape), dtype=BF16, layout=R)


def convolution(context, activation):
    config = ttnn.Conv2dConfig(weights_dtype=BF16, activation=activation)
    return ttnn.conv2d(
        input_tensor=context.tensor(1, 1, 64, 32, layout=R),
        weight_tensor=host_tensor(32, 32, 3, 3),
        bias_tensor=host_tensor(1, 1, 1, 32),
        device=context.device,
        in_channels=32,
        out_channels=32,
        batch_size=1,
        input_height=8,
        input_width=8,
        kernel_size=(3, 3),
        stride=(1, 1),
        padding=(1, 1),
        conv_config=config,
    )


def normalization_cases():
    CASES["softmax_w"] = lambda c: ttnn.softmax(c.tensor(1, 1, 64, 64), dim=-1)
    CASES["softmax_h"] = lambda c: ttnn.softmax(c.tensor(1, 1, 64, 64), dim=-2)
    CASES["softmax_c"] = lambda c: ttnn.softmax(c.tensor(1, 2, 64, 64), dim=1)
    CASES["softmax_w_stable"] = lambda c: ttnn.softmax(
        c.tensor(1, 1, 64, 64), dim=-1, numeric_stable=True
    )
    CASES["softmax_f32"] = lambda c: ttnn.softmax(
        c.tensor(1, 1, 64, 64, dtype=F32),
        dim=-1,
        compute_kernel_config=compute_config(c, fp32=True),
    )
    CASES["layer_norm"] = lambda c: ttnn.layer_norm(c.tensor(1, 1, 64, 64))
    CASES["layer_norm_affine"] = lambda c: ttnn.layer_norm(
        c.tensor(1, 1, 64, 64),
        weight=c.tensor(1, 1, 32, 64),
        bias=c.tensor(1, 1, 32, 64),
    )
    CASES["layer_norm_f32"] = lambda c: ttnn.layer_norm(
        c.tensor(1, 1, 64, 64), compute_kernel_config=compute_config(c, fp32=True)
    )
    CASES["rms_norm"] = lambda c: ttnn.rms_norm(c.tensor(1, 1, 64, 64))
    CASES["batch_norm"] = lambda c: ttnn.batch_norm(
        c.tensor(1, 2, 64, 64),
        running_mean=c.tensor(1, 2, 1, 1),
        running_var=c.tensor(1, 2, 1, 1),
        training=False,
    )
    CASES["group_norm"] = lambda c: ttnn.group_norm(
        c.tensor(1, 1, 64, 64, layout=T),
        num_groups=2,
        core_grid=ttnn.CoreGrid(y=1, x=1),
        inplace=False,
        memory_config=ttnn.DRAM_MEMORY_CONFIG,
        num_out_blocks=1,
    )


def data_movement_cases():
    CASES["tilize"] = lambda c: ttnn.tilize(c.tensor(1, 1, 64, 64, layout=R))
    CASES["tilize_padding"] = lambda c: ttnn.tilize_with_zero_padding(
        c.tensor(1, 1, 50, 50, layout=R)
    )
    CASES["tilize_f32"] = lambda c: ttnn.tilize(
        c.tensor(1, 1, 64, 64, dtype=F32, layout=R)
    )
    CASES["tilize_bf16_to_bf8"] = lambda c: ttnn.tilize(
        c.tensor(1, 1, 64, 64, layout=R), dtype=BF8
    )
    CASES["untilize"] = lambda c: ttnn.untilize(c.tensor(1, 1, 64, 64))
    CASES["untilize_bf8"] = lambda c: ttnn.untilize(c.tensor(1, 1, 64, 64, dtype=BF8))
    CASES["untilize_unpadding"] = lambda c: ttnn.untilize_with_unpadding(
        c.tensor(1, 1, 64, 64), output_tensor_end=(0, 0, 49, 49)
    )
    CASES["clone_typecast"] = lambda c: ttnn.clone(c.tensor(1, 1, 64, 64), dtype=BF8)
    CASES["copy"] = lambda c: copy(c)
    CASES["transpose_wh"] = lambda c: ttnn.transpose(c.tensor(1, 1, 64, 64), -2, -1)
    CASES["transpose_wh_rm"] = lambda c: ttnn.transpose(
        c.tensor(1, 1, 64, 64, layout=R), -2, -1
    )
    CASES["permute"] = lambda c: ttnn.permute(c.tensor(1, 2, 64, 64), (0, 3, 1, 2))
    CASES["max_pool2d"] = lambda c: ttnn.max_pool2d(
        input_tensor=c.tensor(1, 1, 64, 32, layout=R),
        batch_size=1,
        input_h=8,
        input_w=8,
        channels=32,
        kernel_size=[2, 2],
        stride=[2, 2],
        padding=[0, 0],
        dilation=[1, 1],
    )
    CASES["avg_pool2d"] = lambda c: ttnn.avg_pool2d(
        input_tensor=c.tensor(1, 1, 64, 32, layout=R),
        batch_size=1,
        input_h=8,
        input_w=8,
        channels=32,
        kernel_size=[2, 2],
        stride=[2, 2],
        padding=[0, 0],
    )
    CASES["upsample_bilinear"] = lambda c: upsample(c)
    CASES["embedding"] = lambda c: ttnn.embedding(
        c.tensor(1, 32, dtype=U32, layout=R), c.tensor(64, 64, layout=R), layout=T
    )


def copy(context):
    source, target = context.tensor(1, 1, 64, 64), context.tensor(
        1, 1, 64, 64, dtype=BF8
    )
    ttnn.copy(source, target)
    return target


def upsample(context):
    source = context.tensor(1, 8, 8, 32, layout=R)
    config = ttnn.create_sharded_memory_config(
        (1, 8, 8, 32),
        core_grid=ttnn.CoreGrid(y=1, x=1),
        strategy=ttnn.ShardStrategy.HEIGHT,
    )
    return ttnn.upsample(
        ttnn.to_memory_config(source, config), scale_factor=2, mode="bilinear"
    )


def moreh_and_training_cases():
    moreh = ttnn.operations.moreh
    CASES["moreh_softmax"] = lambda c: moreh.softmax(c.tensor(1, 1, 64, 64), dim=3)
    CASES["moreh_logsoftmax"] = lambda c: moreh.logsoftmax(
        c.tensor(1, 1, 64, 64), dim=2
    )
    CASES["moreh_sum_h"] = lambda c: moreh.sum(
        c.tensor(1, 1, 64, 64), dim=2, keepdim=True
    )
    CASES["moreh_mean_w"] = lambda c: moreh.mean(
        c.tensor(1, 1, 64, 64), dim=3, keepdim=True
    )
    CASES["moreh_matmul"] = lambda c: moreh.matmul(
        c.tensor(1, 1, 64, 64), c.tensor(1, 1, 64, 64)
    )
    CASES["moreh_dot"] = lambda c: moreh.dot(
        c.tensor(1, 1, 1, 64), c.tensor(1, 1, 1, 64)
    )
    CASES["moreh_norm"] = lambda c: moreh.norm(c.tensor(1, 1, 64, 64), p=2.0, dim=3)
    CASES["moreh_cumsum"] = lambda c: moreh.cumsum(c.tensor(1, 2, 64, 64), dim=1)
    CASES["moreh_layer_norm"] = lambda c: moreh.layer_norm(
        c.tensor(1, 1, 64, 64), 1, 1e-5
    )[0]
    CASES["moreh_group_norm"] = lambda c: moreh.group_norm(c.tensor(1, 2, 64, 64), 1)[0]
    CASES["dropout"] = lambda c: ttnn.experimental.dropout(
        c.tensor(1, 1, 64, 64), seed=1, probability=0.2, scale=1.25
    )
    CASES["rand"] = lambda c: ttnn.rand(
        (1, 1, 64, 64), device=c.device, dtype=BF16, layout=T
    )
    CASES["bernoulli"] = lambda c: ttnn.bernoulli(c.tensor(1, 1, 64, 64), seed=1)


for register_cases in (
    binary_cases,
    unary_cases,
    reduction_cases,
    matrix_cases,
    normalization_cases,
    data_movement_cases,
    moreh_and_training_cases,
):
    register_cases()


def main():
    if sys.argv[1] == "--list":
        print("\n".join(CASES))
        return
    device = ttnn.open_device(device_id=0, l1_small_size=16384)
    try:
        output = CASES[sys.argv[1]](Context(device))
        output = output[0] if isinstance(output, (tuple, list)) else output
        values = ttnn.to_torch(output).to(torch.float64)
        print(
            json.dumps(
                {
                    "case": sys.argv[1],
                    "finite": bool(torch.isfinite(values).all()),
                    "sum": float(values.sum()),
                }
            )
        )
    finally:
        ttnn.close_device(device)


if __name__ == "__main__":
    main()
