"""Exponent section size that the packer gets for short BFP8 tiles, by configuration and
by reconfiguration.

Compares `llk_pack_hw_configure` with `pack_reconfig_data_format<true>` through the
unmodified API and records the reports of the sanitizer and of LLK_ASSERT. The last
kernel does the same with 16-bit output.
"""

import argparse
import json
from pathlib import Path

from run_hook_experiments import CB, Harness

FIELD = "THCON_SEC0_REG1_Exp_section_size"
OUTPUTS = {
    "32x32": ("same_family_format", 64),
    "16x32": ("bfp8_two_faces", 32),
    "8x32": ("bfp8_short_faces", 16),
}
FAMILY = {
    "thread": "pack",
    "includes": ["api/compute/pack.h", "api/compute/reconfig_data_format.h"],
}
CONFIGURE = "llk_pack_hw_configure<DST_ACCUM_MODE>({0}); llk_pack_init({0});"


def field_value(state, words):
    for index, fields in words.items():
        for name, mask in fields:
            if name == FIELD:
                return (state["cfg", index] & mask) // (mask & -mask)
    raise KeyError(FIELD)


def kernels(output, start):
    reconfigure = f"pack_reconfig_data_format<true>({CB[output]});"
    execute = f"pack_tile(0, {CB[output]});"
    return {
        "configure": [CONFIGURE.format(CB[output]), execute],
        "reconfigure": [f"{CONFIGURE.format(CB[start])} {reconfigure}", execute],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("--metal", "--sfpi", "--work", "--out"):
        parser.add_argument(option, type=Path, required=True)
    args = parser.parse_args()
    harness, report = Harness(args.metal, args.sfpi, args.work), []
    cases = {
        (shape, path): phases
        for shape, (output, _) in OUTPUTS.items()
        for path, phases in kernels(output, "same_family_format").items()
    }
    cases |= {
        ("8x32, 16-bit", path): phases
        for path, phases in kernels("face_r_dim", "base").items()
    }
    for arch in ("wormhole", "blackhole"):
        for (shape, path), run in harness.run(
            arch, "exponent_section", FAMILY, cases
        ).items():
            report.append(
                {
                    "arch": arch,
                    "tile": shape,
                    "path": path,
                    "exponents_per_tile": OUTPUTS.get(shape, (None, None))[1],
                    "exponent_section_bytes": 16
                    * field_value(run.states[1], harness.names(arch)[0]),
                    "sanitizer": run.sanitizer,
                    "llk_assert": run.asserts,
                    "unmodelled": run.unmodelled,
                }
            )
    args.out.write_text(json.dumps(report, indent=1) + "\n")
    for row in report:
        print(*row.values())


if __name__ == "__main__":
    main()
