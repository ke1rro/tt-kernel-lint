#!/usr/bin/env python3
"""Inventory every SAN_HOOK and every LLK API function without one, for Wormhole and
Blackhole.

The scan is textual: comments and string bodies are blanked, braces are matched, and a
function is a brace block whose header ends in a parameter list. Counts are therefore
source counts, not counts of instantiated hooks.

Usage: hook_inventory.py --metal <tt-metal root> --out <json>
"""

import argparse
import collections
import json
import re
import subprocess
from pathlib import Path

ARCHES = {"wormhole": "wormhole_b0", "blackhole": "blackhole"}
HARDWARE = re.compile(
    r"\bTTI?_[A-Z][A-Z0-9_]*\s*\(|\b_llk_\w+_?\s*(?:<|\()|\bcfg_(?:reg_rmw_tensix|"
    r"write|rmw)\b|"
    r"\bckernel::sfpu::\w+|\bsfpu::\w+|\bt6_(?:semaphore|mutex)_\w+|"
    r"\bsemaphore_(?:post|get)\b|"
    r"\bckernel_(?:unpack_)?template\b|\baddr_mod_t\b|\bmath::(?:set|reset|clear|inc|"
    r"_)\w+|\b(?:dst_reg|sfpi::)\b|"
    r"\bmailbox_(?:read|write)\b|\breg_write\b"
)
CALL = re.compile(r"\b((?:llk|_sfpu)_\w+)\s*(?=<|\()")
NOT_FUNCTION = {
    "if",
    "for",
    "while",
    "switch",
    "catch",
    "constexpr",
    "return",
    "sizeof",
    "decltype",
    "do",
    "else",
}
FAMILIES = [
    (
        "sfpu",
        r"sfpu|/llk_sfpu/|rope|cumsum|welford|ema|topk|moe_gate|softmax_k|softmax",
    ),
    ("matmul", r"matmul|custom_mm|_mm_|_mm\b|compressed"),
    ("reduce", r"reduce|rmsnorm"),
    ("tilize_untilize", r"tilize"),
    ("transpose", r"transpose"),
    ("datacopy_unary", r"unary_datacopy|unpack_A|top32|hadamard"),
    ("eltwise_binary", r"binary|unpack_AB|bcast|scalar"),
    ("pack", r"pack_"),
    ("common_config", r"common|configure|debug|hash"),
]


def blank(text):
    """Replace comments and literal bodies with spaces, keeping offsets and newlines."""
    pattern = re.compile(
        r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])\'', re.S
    )
    return pattern.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), text)


def match_close(text, start, opening, closing):
    depth = 0
    for index in range(start, len(text)):
        if text[index] == opening:
            depth += 1
        elif text[index] == closing:
            depth -= 1
            if depth == 0:
                return index
    raise ValueError("unbalanced")


def join_macros(text):
    """Blank preprocessor directives so that macro bodies and conditions do not disturb
    brace matching."""
    return re.sub(
        r"^[ \t]*#(?:[^\n\\]|\\.|\\\n)*",
        lambda m: re.sub(r"[^\n]", " ", m.group(0)),
        text,
        flags=re.M,
    )


def header_name(header):
    header = header.rstrip()
    header = re.sub(
        r"\)\s*(?:const|noexcept|override|->\s*[\w:<>\s*&]+)\s*$", ")", header
    )
    if not header.endswith(")"):
        return None
    depth, index = 0, len(header) - 1
    while index >= 0:
        if header[index] == ")":
            depth += 1
        elif header[index] == "(":
            depth -= 1
            if depth == 0:
                break
        index -= 1
    names = re.findall(r"([A-Za-z_]\w*)\s*$", header[:index])
    if not names or names[0] in NOT_FUNCTION:
        return None
    return names[0]


def functions(text):
    """Yield (name, header start, body start, body end) for every outermost function
    definition."""
    code = join_macros(text)
    stack, last = [], 0
    index = 0
    while index < len(code):
        char = code[index]
        if char == "{":
            header = code[last:index]
            name = header_name(header)
            if name:
                end = match_close(code, index, "{", "}")
                start = last + len(header) - len(header.lstrip())
                yield name, start, index, end
                index = end + 1
                last = index
                continue
            stack.append(index)
            last = index + 1
        elif char in "};":
            last = index + 1
        index += 1


def split_arguments(text):
    parts, depth, begin = [], 0, 0
    for index, char in enumerate(text):
        if char in "(<[{":
            depth += 1
        elif char in ")>]}":
            depth -= 1
        elif char == "," and depth == 0:
            parts.append(text[begin:index])
            begin = index + 1
    parts.append(text[begin:])
    return [" ".join(part.split()) for part in parts if part.strip()]


def parse_hook(body):
    body = " ".join(body.split())
    head = re.match(r"(\w+)\s*", body)
    kind = head.group(1)
    rest = body[head.end() :]
    operation = None
    if rest.startswith("<"):
        end = match_close(rest, 0, "<", ">")
        operation = rest[1:end].strip()
        rest = rest[end + 1 :].strip()
    close = match_close(rest, 0, "(", ")")
    fields, discarded, other = [], [], []
    for argument in split_arguments(rest[1:close]):
        if argument.startswith("StateVal"):
            end = match_close(argument, argument.index("<"), "<", ">")
            fields.append(
                {
                    "field": argument[argument.index("<") + 1 : end].replace(" ", ""),
                    "value": argument[argument.index("(", end) + 1 : -1].strip(),
                }
            )
        elif argument.startswith("StateDiscard"):
            end = match_close(argument, argument.index("<"), "<", ">")
            discarded.append(
                {
                    "type": argument[argument.index("<") + 1 : end],
                    "value": argument[argument.index("(", end) + 1 : -1].strip(),
                }
            )
        else:
            other.append(argument)
    return {
        "class": kind,
        "operation": operation,
        "fields": fields,
        "discarded": discarded,
        "other": other,
    }


def family(path, function):
    key = f"{path}:{function}"
    for name, pattern in FAMILIES:
        if re.search(pattern, key):
            return name
    return "other"


def exu(path, function, hook=None):
    text = f"{Path(path).name} {function}"
    if hook and hook["operation"]:
        return {
            "OperationUnpack": "unpack",
            "OperationFpu": "fpu",
            "OperationPack": "pack",
        }[
            re.match(
                r"OperationUnpack|OperationFpu|OperationPack", hook["operation"]
            ).group(0)
        ]
    for unit, pattern in (
        ("sfpu", r"sfpu"),
        ("unpack", r"unpack"),
        ("pack", r"pack"),
        ("math", r"math"),
    ):
        if re.search(pattern, text) or (unit == "sfpu" and "llk_sfpu" in path):
            return unit
    return "unknown"


def scan(root, files):
    hooks, defined, unparsed = [], [], []
    for path in files:
        raw = path.read_text()
        text = blank(raw)
        relative = str(path.relative_to(root))

        def line_of(offset, text=text):
            return text.count("\n", 0, offset) + 1

        try:
            spans = list(functions(text))
        except ValueError:
            if "SAN_HOOK" in raw:
                raise
            unparsed.append(relative)
            continue
        for match in re.finditer(r"\bSAN_HOOK\s*\(", text):
            open_paren = match.end() - 1
            close = match_close(text, open_paren, "(", ")")
            hook = parse_hook(text[open_paren + 1 : close])
            owner = next((s for s in spans if s[2] < match.start() < s[3]), None)
            name = owner[0] if owner else None
            conditional = False
            if owner:
                prefix = text[owner[2] + 1 : match.start()]
                conditional = prefix.count("{") > prefix.count("}")
            hooks.append(
                {
                    "file": relative,
                    "line": line_of(match.start()),
                    "function": name,
                    "function_line": line_of(owner[1]) if owner else None,
                    "in_nested_block": conditional,
                    "family": family(relative, name),
                    "exu": exu(relative, name or "", hook),
                    **hook,
                }
            )
        for name, start, body_start, body_end in spans:
            body = text[body_start : body_end + 1]
            signature = " ".join(text[start:body_start].split())
            defined.append(
                {
                    "file": relative,
                    "line": line_of(start),
                    "function": name,
                    "hook_classes": sorted(
                        set(re.findall(r"SAN_HOOK\s*\(\s*(\w+)", body))
                    ),
                    "hardware": sorted(
                        set(re.sub(r"[\s<(]+$", "", h) for h in HARDWARE.findall(body))
                    )[:12],
                    "calls": sorted(set(CALL.findall(body)) - {name}),
                    "self_call": bool(re.search(r"\b" + name + r"\s*[<(]", body)),
                    "body_empty": not re.sub(r"[{}\s]", "", body),
                    "signature": signature[:300],
                }
            )
    return hooks, defined, unparsed


def close_over_calls(defined):
    """Classify each function by how control reaches hardware from it."""
    by_name = collections.defaultdict(list)
    for entry in defined:
        by_name[entry["function"]].append(entry)

    def reaches(name, predicate, seen):
        if name in seen:
            return False
        seen.add(name)
        return any(
            predicate(e) or any(reaches(c, predicate, seen) for c in e["calls"])
            for e in by_name.get(name, ())
        )

    for entry in defined:
        direct_hardware = bool(entry["hardware"])
        delegated = [c for c in entry["calls"] if c in by_name]
        if entry["self_call"]:
            delegated.append(entry["function"])
        hooked_callee = any(
            reaches(c, lambda e: bool(e["hook_classes"]), set()) for c in delegated
        )
        hardware_callee = any(
            reaches(c, lambda e: bool(e["hardware"]), set()) for c in delegated
        )
        if entry["hook_classes"]:
            status = (
                "unsupported" if entry["hook_classes"] == ["unsupported"] else "hooked"
            )
        elif direct_hardware:
            status = "hardware_without_hook"
        elif hooked_callee:
            status = "delegates_to_hooked"
        elif hardware_callee:
            status = "delegates_to_unhooked_hardware"
        elif entry["body_empty"]:
            status = "empty_body"
        else:
            status = "no_hardware_access_found"
        entry["status"] = status


def summarise(hooks):
    table = collections.defaultdict(collections.Counter)
    for hook in hooks:
        table[hook["family"]][hook["class"]] += 1
    operations = collections.defaultdict(collections.Counter)
    for hook in hooks:
        if hook["operation"]:
            operations[hook["operation"]][hook["class"]] += 1
    return {
        "total": len(hooks),
        "by_class": dict(collections.Counter(h["class"] for h in hooks)),
        "by_family": {k: dict(v) for k, v in sorted(table.items())},
        "by_operation": {k: dict(v) for k, v in sorted(operations.items())},
        "by_exu": {
            k: dict(collections.Counter(h["class"] for h in hooks if h["exu"] == k))
            for k in sorted({h["exu"] for h in hooks})
        },
        "fields_stated": sum(len(h["fields"]) for h in hooks),
        "parameters_discarded": sum(len(h["discarded"]) for h in hooks),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--metal", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    root = args.metal.resolve()
    revision = subprocess.run(
        ["git", "-C", str(root), "rev-parse", "HEAD"], capture_output=True, text=True
    ).stdout.strip()

    report = {"tt_metal_revision": revision, "architectures": {}}
    scopes = {
        arch: sorted((root / "tt_metal/hw/ckernels" / directory).rglob("*.h"))
        for arch, directory in ARCHES.items()
    }
    scopes["compute_api_shared"] = sorted(
        (root / "tt_metal/hw/inc/api/compute").rglob("*.h")
    )
    scopes["firmware"] = sorted((root / "tt_metal/hw/firmware").rglob("*.cc"))
    for scope, files in scopes.items():
        hooks, defined, unparsed = scan(root, files)
        grep = sum(len(re.findall(r"\bSAN_HOOK\b", f.read_text())) for f in files)
        close_over_calls(defined)
        orphans = [h for h in hooks if h["function"] is None]
        report["architectures"][scope] = {
            "files_scanned": len(files),
            "files_unparsed_without_hooks": unparsed,
            "textual_SAN_HOOK_occurrences": grep,
            "summary": summarise(hooks),
            "hooks_without_enclosing_function": len(orphans),
            "hooks": hooks,
            "function_status_counts": dict(
                collections.Counter(d["status"] for d in defined)
            ),
            "functions": (
                [
                    d
                    for d in defined
                    if d["function"].startswith(
                        ("llk_", "_sfpu_", "set_", "should_", "get_")
                    )
                ]
                if scope in ARCHES
                else []
            ),
        }
        if grep != len(hooks) or orphans:
            places = [(o["file"], o["line"]) for o in orphans]
            print(f"WARNING {scope}: grep={grep} parsed={len(hooks)} orphans={places}")
    for scope in ARCHES:
        functions_seen = report["architectures"][scope]["functions"]
        covered = {
            call for d in functions_seen if d["hook_classes"] for call in d["calls"]
        }
        report["architectures"][scope]["unhooked_llk_entry_points"] = [
            {
                "file": d["file"],
                "line": d["line"],
                "function": d["function"],
                "reaches": d["hardware"] or d["calls"],
            }
            for d in functions_seen
            if d["function"].startswith("llk_")
            and d["function"] not in covered
            and d["status"]
            in ("hardware_without_hook", "delegates_to_unhooked_hardware")
        ]
    args.out.write_text(json.dumps(report, indent=1) + "\n")

    for scope, data in report["architectures"].items():
        print(
            scope,
            data["files_scanned"],
            data["summary"]["total"],
            data["summary"]["by_class"],
            data["function_status_counts"],
        )


if __name__ == "__main__":
    main()
