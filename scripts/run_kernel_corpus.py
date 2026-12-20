"""Inventory TT-Metal kernels and run resumable Wormhole captures."""

import argparse
import hashlib
import json
import os
import re
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CAP = ROOT / "tt-kernel-lint-captures"
OUT = Path(os.environ.get("TTKL_CORPUS_DIR", CAP / "corpus")).resolve()
METAL = Path(os.environ.get("TTKL_METAL_ROOT", ROOT / "tt-metal")).resolve()
CLI = ROOT / "build/ttkl"
SUITES = (
    "tests/ttnn/unit_tests/operations",
    "tests/ttnn/nightly/unit_tests/operations",
    "tests/ttnn/unit_tests/kernel_lib",
)


def save(path, data):
    temp = path.with_suffix(".tmp")
    temp.write_text(json.dumps(data, indent=2) + "\n")
    temp.replace(path)


def read(path, default=None):
    return json.loads(path.read_text()) if path.exists() else default


def output(*cmd, cwd=ROOT):
    return subprocess.check_output(cmd, cwd=cwd, text=True).strip()


def metal_env():
    env = dict(os.environ)
    for key in (
        "LD_LIBRARY_PATH",
        "TT_METAL_SIMULATOR",
        "CPATH",
        "C_INCLUDE_PATH",
        "CPLUS_INCLUDE_PATH",
        "TTKL_INPUT_LOG",
    ):
        env.pop(key, None)
    env.update(
        TTKL_METAL_ROOT=str(METAL),
        TT_METAL_HOME=str(METAL),
        TT_METAL_RUNTIME_ROOT=str(METAL),
        PYTHONPATH=f"{METAL}/ttnn:{METAL}:" + env.get("PYTHONPATH", ""),
    )
    return env


def run(command, log, timeout, cwd=ROOT):
    start = time.monotonic()
    with log.open("w") as stream:
        proc = subprocess.Popen(
            command,
            cwd=cwd,
            env=metal_env(),
            stdout=stream,
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )
        try:
            code = proc.wait(timeout)
        except (subprocess.TimeoutExpired, KeyboardInterrupt) as error:
            os.killpg(proc.pid, signal.SIGTERM)
            time.sleep(2)
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            proc.wait()
            if isinstance(error, KeyboardInterrupt):
                raise
            code = 124
    return dict(code=code, seconds=round(time.monotonic() - start, 3))


def discover(paths):
    catalog = OUT / "test_cases.json"
    cases = read(catalog, {})
    for path in paths:
        log = OUT / (path.replace("/", "_") + ".log")
        result = run(
            [
                "python3",
                "-B",
                "-m",
                "pytest",
                "-o",
                "addopts=--import-mode=importlib",
                "-p",
                "no:cacheprovider",
                "--collect-only",
                "--continue-on-collection-errors",
                "-q",
                path,
            ],
            log,
            300,
            METAL,
        )
        nodes = [
            s
            for s in log.read_text(errors="replace").splitlines()
            if re.match(r"^[\w./-]+\.py::", s)
        ]
        cases[path] = dict(**result, log=log.name, nodes=nodes)
        save(catalog, cases)
        print(path, result, len(nodes), flush=True)


def inventory():
    paths = output("git", "ls-files", cwd=METAL).splitlines()
    kernels = {}
    refs = {}
    for path in paths:
        if (
            not path.endswith((".cpp", ".cc", ".hpp", ".h"))
            or not (METAL / path).is_file()
        ):
            continue
        source = (METAL / path).read_text(errors="replace")
        for target in re.findall(r'"([\w./-]+\.cpp)"', source):
            refs.setdefault(target, []).append(path)
        if not path.endswith((".cpp", ".cc")):
            continue
        api = "api/compute/" in source or "compute_kernel_api/" in source
        entry = bool(re.search(r"\b(?:kernel_main|MAIN)\s*\(", source))
        if api or "/compute/" in path or (entry and "NAMESPACE" in source):
            kernels[path] = dict(api=api, entry=entry, factories=[])
    for path, hosts in refs.items():
        if path in kernels:
            kernels[path]["factories"] = hosts
        elif "/compute/" in path and path in paths:
            kernels[path] = dict(factories=hosts)

    print(len(kernels), "candidates")
    env = metal_env()
    bindings = subprocess.check_output(
        ["python3", "-B", "-c", "import ttnn;print(ttnn.__file__,ttnn._ttnn.__file__)"],
        cwd=METAL,
        env=env,
        text=True,
    )
    if bindings.splitlines()[-1].count(str(METAL)) < 2:
        raise SystemExit("TTNN bindings outside selected checkout")
    baseline = dict(
        metal=str(METAL),
        revision=output("git", "rev-parse", "HEAD", cwd=METAL),
        ttkl=output("git", "rev-parse", "HEAD"),
        checks=output(CLI, "--list-checks", "--no-config"),
        hashes=output("sha256sum", CLI, "specs/api_spec.yaml"),
        bindings=bindings.splitlines()[-1],
        devices=[str(p) for p in Path("/dev/tenstorrent").glob("*")],
        sfpi=json.loads(
            output("python3", "scripts/check_sfpi.py", "--metal-root", METAL)
        ),
    )
    file = OUT / "environment.json"
    if read(file, baseline) != baseline:
        raise SystemExit("Environment changed. Select a fresh corpus directory.")
    save(file, baseline)
    save(OUT / "inventory.json", kernels)


def select(modules, index, paths=None):
    groups = {}
    for path, group in read(OUT / "test_cases.json", {}).items():
        if paths is not None and path not in paths:
            continue
        for node in group["nodes"]:
            module = node.split("::")[0]
            if not re.search(modules, module):
                continue
            if index is None or not re.search(
                r"invalid|negative|raises|error_msg=(?!None)|timeout|hang|"
                r"multi_device|mesh_device|blackhole|perf_|stress|oom",
                node,
                re.I,
            ):
                groups.setdefault(module, []).append(node)
    if index is None:
        return [node for nodes in groups.values() for node in nodes]
    return [nodes[index] for nodes in groups.values() if len(nodes) > index]


def capture(nodes, timeout, native=False, analyze_now=False):
    progress = OUT / "progress.json"
    state = read(progress, {})
    for node in dict.fromkeys(nodes):
        if node in state:
            continue
        CAP.mkdir(exist_ok=True)
        if shutil.disk_usage(CAP).free < 100 * 2**30:
            raise SystemExit("Disk reserve reached")
        key = hashlib.sha256(node.encode()).hexdigest()[:16]
        log = OUT / (key + ".log")
        if native:
            directory = Path(tempfile.mkdtemp(prefix="cli.", dir=CAP))
            revision = read(OUT / "environment.json")["revision"]
            (directory / "revision").write_text(revision + "\n")
            command = shlex.split(node)
            result = run(
                [CLI, "capture", "-o", directory, "--", *command], log, timeout, METAL
            )
        else:
            result = run([ROOT / "capture_pytest.sh", node], log, timeout)
        data = log.read_text(errors="replace")
        path = re.search(r"^Capture: (.+)$", data, re.M)
        result.update(
            log=log.name,
            capture=str(directory) if native else (path[1] if path else ""),
            pytest=re.findall(r"^=+ (.*?) in [0-9.]+s.*?=+$", data, re.M),
        )
        state[node] = result
        save(progress, state)
        print(node[:100], result, flush=True)
        if result["code"] == 124 or re.search(
            "device hang|watchdog detected|failed to open device|"
            "no devices detected|device timeout|device is in a bad state",
            data,
            re.I,
        ):
            raise SystemExit("Device or timeout failure. Inspect " + str(log))
        if analyze_now and result["capture"]:
            replay([result["capture"]])


def analyze(path, ctx, target):
    name = ctx["kernel"] + "/" + ctx["variant"]
    cmd = [
        CLI,
        "check",
        "-o",
        path,
        "--no-config",
        "--format=json",
        "--kernel",
        name,
        "--role",
        ctx["role"],
    ]
    start = time.monotonic()
    with target.with_suffix(".out").open("w") as out, target.with_suffix(".err").open(
        "w"
    ) as err:
        proc = subprocess.Popen(cmd, env=metal_env(), stdout=out, stderr=err)
        _, status, usage = os.wait4(proc.pid, 0)
        proc.returncode = os.waitstatus_to_exitcode(status)
    try:
        report = read(target.with_suffix(".out"))
    except json.JSONDecodeError:
        report = {}
    summary = report.get("summary", {})
    report.update(
        seconds=round(time.monotonic() - start, 4),
        rss_kib=usage.ru_maxrss,
        code=proc.returncode,
        ok=proc.returncode == 0 and summary.get("analyzed") == 1,
    )
    save(target, report)


def replay(paths):
    registry = OUT / "captures.json"
    captures = read(registry, {})
    for path in paths:
        path = Path(path).resolve()
        manifest = read(path / "manifest.json")
        if not manifest:
            print("No manifest", path)
            continue
        if (path / "revision").exists() and (
            path / "revision"
        ).read_text().strip() != read(OUT / "environment.json")["revision"]:
            raise SystemExit("Different TT-Metal revision: " + str(path))
        if path.name in captures and captures[path.name] != str(path):
            raise SystemExit("Duplicate capture name")
        if path.name not in captures:
            captures[path.name] = str(path)
            save(registry, captures)
        folder = OUT / "results" / path.name
        folder.mkdir(parents=True, exist_ok=True)
        for i, ctx in enumerate(manifest["contexts"]):
            target = folder / f"{i}.json"
            if not target.exists():
                analyze(path, ctx, target)
        print(path.name, len(manifest["contexts"]), flush=True)


def saved_captures():
    paths = list(read(OUT / "captures.json", {}).values())
    paths.extend(
        x["capture"] for x in read(OUT / "progress.json", {}).values() if x["capture"]
    )
    for pattern in ("cli.*", "pytest.*"):
        for path in sorted(CAP.glob(pattern)):
            if (path / "manifest.json").exists():
                paths.append(str(path))
    return list(dict.fromkeys(paths))


def hosts(path, build):
    commands = read(path)
    if not isinstance(commands, list) or not commands:
        raise SystemExit(f"Missing or empty command list: {path}")
    for cmd in commands:
        if (
            not isinstance(cmd, list)
            or not cmd
            or not all(isinstance(x, str) for x in cmd)
        ):
            raise SystemExit("Expected arrays of command arguments")
        executable = (build / cmd[0]).resolve()
        if not executable.is_file() or not os.access(executable, os.X_OK):
            raise SystemExit(f"Missing host executable: {executable}")
        yield shlex.join([str(executable), *cmd[1:]])


def suite_paths():
    for base in SUITES:
        directory = METAL / base
        if not directory.is_dir():
            continue
        for p in sorted(directory.iterdir()):
            if (p.is_dir() and any(p.rglob("test_*.py"))) or p.match("test_*.py"):
                yield str(p.relative_to(METAL))


def sweep(args):
    try:
        replay(saved_captures())
        if args.offline:
            return
        if args.native:
            capture(
                hosts(args.native, args.build),
                args.timeout,
                native=True,
                analyze_now=True,
            )
        paths = args.paths or list(suite_paths())
        previous = read(OUT / "test_cases.json", {})
        discover([p for p in paths if p not in previous])
        nodes = select(args.modules, None if args.all_cases else 0, paths)
        if not nodes:
            raise SystemExit("No pytest cases selected. Check collection logs.")
        print(f"{len(nodes)} pytest cases selected", flush=True)
        capture(nodes, args.timeout, analyze_now=True)
    finally:
        subprocess.run(
            [sys.executable, "-B", ROOT / "scripts/report_kernel_corpus.py"], check=True
        )
        print("Reports:", OUT / "reports", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("inventory")
    commands.add_parser("discover").add_argument("paths", nargs="+")
    live = commands.add_parser("capture")
    live.add_argument(
        "--modules", help="Regular expression matching collected module paths"
    )
    live.add_argument("--index", type=int, default=0)
    live.add_argument("--timeout", type=int, default=240)
    live.add_argument("nodes", nargs="*")
    native = commands.add_parser("native", help="Run upstream host commands from JSON")
    native.add_argument("commands", type=Path)
    native.add_argument("--timeout", type=int, default=240)
    commands.add_parser("replay").add_argument("paths", nargs="*", type=Path)
    batch = commands.add_parser("run", help="Capture, analyze and export reports")
    batch.add_argument(
        "--offline", action="store_true", help="Replay local manifests only"
    )
    batch.add_argument(
        "--all-cases",
        action="store_true",
        help="Every collected parameterization, including negative cases",
    )
    batch.add_argument("--modules", default=".*", help="Module path regex")
    batch.add_argument("--timeout", type=int, default=240)
    batch.add_argument("--native", type=Path, help="Additional host commands in JSON")
    for cmd in (batch, native):
        cmd.add_argument(
            "--build",
            type=Path,
            default=OUT / "metal-build",
            help="Base directory for relative native executables",
        )
    batch.add_argument("paths", nargs="*", help="Upstream pytest paths")
    args = parser.parse_args()
    OUT.mkdir(exist_ok=True, parents=True)
    if args.action == "discover":
        discover(args.paths)
        return
    if (
        args.action == "run"
        and args.offline
        and (args.native or args.paths or args.all_cases or args.modules != ".*")
    ):
        parser.error("--offline replays all saved manifests without live options")
    if args.action == "run" and not args.offline:
        if not list(Path("/dev/tenstorrent").glob("*")):
            parser.error("No hardware device")
        inventory()
        sweep(args)
        return
    if args.action in ("inventory", "capture", "native"):
        inventory()
    if args.action == "native":
        capture(hosts(args.commands, args.build), args.timeout, True)
    if args.action == "capture":
        nodes = args.nodes
        if args.modules:
            nodes += select(args.modules, args.index)
        if not list(Path("/dev/tenstorrent").glob("*")):
            parser.error("No hardware device")
        if not nodes:
            parser.error("No cases selected")
        capture(nodes, args.timeout)
    if args.action in ("replay", "run"):
        baseline = read(OUT / "environment.json")
        if not baseline or baseline["hashes"] != output(
            "sha256sum", CLI, "specs/api_spec.yaml"
        ):
            parser.error("Missing baseline or changed binary/specification")
        if args.action == "run":
            sweep(args)
            return
        replay(
            args.paths
            or [
                x["capture"]
                for x in read(OUT / "progress.json", {}).values()
                if x["capture"]
            ]
        )


if __name__ == "__main__":
    main()
