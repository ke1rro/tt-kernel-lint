#!/usr/bin/env python3
"""Build san_semantics.cpp against the vendored sanitizer headers and record each
verdict.

Usage: run_san_semantics.py --metal <tt-metal root> --fmt <dir containing fmt/> --out
<json>
"""

import argparse
import json
import re
import subprocess
import tempfile
from pathlib import Path

EXPECTED_BY_CONTRACT = {
    "control_execute_without_init": "violated",
    "control_operation_mismatch": "violated",
    "control_field_mismatch": "violated",
    "valid_lifecycle": "ok",
    "execute_after_uninit": "violated",
    "execute_after_execute_and_uninit": "violated",
    "double_uninit": "violated",
    "missing_uninit_of_nonhoistable_before_other_init": "violated",
    "missing_uninit_of_nonhoistable_at_kernel_end": "violated",
    "execute_with_field_never_given_to_init": "unknown",
    "init_field_not_restated_by_execute": "unknown",
    "execute_operand_never_configured": "unknown",
    "init_operand_never_configured": "unknown",
    "init_operand_differs_from_configured_no_execute": "ok",
    "init_operand_differs_from_configured_then_execute": "violated",
    "reconfigure_after_init_before_execute": "violated",
    "reconfigure_away_and_back": "ok",
    "init_before_any_configure_no_operands": "unknown",
    "reconfigure_without_configure": "ok",
    "configure_twice_with_different_values": "ok",
    "configure_between_init_and_execute_unrelated_field": "ok",
    "silent_zone_hides_violation": "suppressed",
    "silent_init_still_replaces_seated_operation": "violated",
    "silent_reconfigure_still_updates_operand": "violated",
    "thread_init_forgets_configured_state": "unknown",
    "thread_init_forgets_seated_operation": "unknown",
    "fpu_drift_from_srcb_format_invisible": "unknown",
    "previous_api_class_after_all_hooks": "ok",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--metal", type=Path, required=True)
    parser.add_argument("--fmt", type=Path, required=True)
    parser.add_argument("--cxx", default="clang++-20")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()

    source = Path(__file__).with_name("san_semantics.cpp")
    include = args.metal / "tt_metal/tt-llk/tools/include"
    results = {}
    with tempfile.TemporaryDirectory() as work:
        binaries = {}
        for mode, define in (
            ("print", "-DDEBUG_PRINT_ENABLED"),
            ("assert", "-DENABLE_LLK_ASSERT"),
        ):
            binary = Path(work) / mode
            subprocess.run(
                [
                    args.cxx,
                    "-std=c++17",
                    "-Wall",
                    "-Wextra",
                    "-Wno-nested-anon-types",
                    "-DLLK_SAN_ENABLE",
                    "-DCOMPILE_FOR_TRISC=0",
                    "-DLLK_SAN_SETTING_HOST_DEPS=1",
                    "-DLLK_SAN_SETTING_FAULT=1",
                    "-DLLK_SAN_SETTING_PEDANTIC=1",
                    define,
                    f"-I{include}",
                    f"-isystem{args.fmt}",
                    str(source),
                    "-o",
                    str(binary),
                ],
                check=True,
            )
            binaries[mode] = binary
        names = subprocess.run(
            [binaries["print"]], check=True, capture_output=True, text=True
        ).stdout.split()
        assert set(names) == set(EXPECTED_BY_CONTRACT), set(names) ^ set(
            EXPECTED_BY_CONTRACT
        )
        for name in names:
            printed = subprocess.run(
                [binaries["print"], name], capture_output=True, text=True
            )
            asserted = subprocess.run(
                [binaries["assert"], name], capture_output=True, text=True
            )
            levels = re.findall(r"llk::san \]─\[ (\w+)\s*\]", printed.stdout)
            texts = re.findall(r"───\n│  (.*?)\n", printed.stdout)
            results[name] = {
                "contract_reading": EXPECTED_BY_CONTRACT[name],
                "reports": len(levels),
                "levels": sorted(set(levels)),
                "messages": texts,
                "recorded_unknown_printed": "UNKNOWN (value never recorded?)"
                in printed.stdout,
                "assert_build_aborted": asserted.returncode == -6,
                "stderr": printed.stderr.strip(),
            }
    args.out.write_text(json.dumps(results, indent=2, ensure_ascii=False) + "\n")
    for name, entry in results.items():
        print(
            f"{name:58s} contract={entry['contract_reading']:10s}",
            f"reports={entry['reports']} abort={entry['assert_build_aborted']}",
            f"{entry['messages']} {entry['stderr']}",
        )


if __name__ == "__main__":
    main()
