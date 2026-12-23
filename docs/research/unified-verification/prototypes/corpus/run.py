"""Run a command from the pinned TT-Metal build and record what happened.

usage: run.py NAME TARGET [--trace] [--set VAR=VALUE]... [--timeout S] [--out DIR] --
       COMMAND...
TARGET is wh, bh (simulator) or card (Blackhole silicon). A card run takes the device
lock. Writes DIR/NAME.{log,json,trace} and uses DIR/NAME.cache as an empty JIT cache."""

import argparse
import fcntl
import json
import os
import shutil
import signal
import subprocess
import sys
import time

ENV = "/home/user/ttkl-env"


def environment(args, out):
    env = {
        k: v
        for k, v in os.environ.items()
        if k not in ("LD_LIBRARY_PATH", "PYTHONPATH", "ARCH_NAME")
        and not k.startswith(("TT_", "TTSIM_"))
    }
    env.update(
        TT_METAL_HOME=f"{ENV}/tt-metal",
        TT_METAL_RUNTIME_ROOT=f"{ENV}/tt-metal",
        CCACHE_DISABLE="1",
        TT_METAL_CACHE=f"{out}/{args.name}.cache",
        TT_METAL_LOGS_PATH=f"{out}/{args.name}.cache",
        TT_METAL_LOG_KERNELS_COMPILE_COMMANDS="1",
        TT_LOGGER_LEVEL="info",
    )
    if args.target != "card":
        kind = "trace" if args.trace else "plain"
        env.update(
            TT_METAL_SIMULATOR=f"{ENV}/simbuild/{kind}/src/_out/{args.target}"
            "/libttsim.so",
            TT_METAL_SLOW_DISPATCH_MODE="1",
            TT_METAL_DISABLE_SFPLOADMACRO="1",
        )
        if args.trace:
            env["TTSIM_TRACE"] = f"{out}/{args.name}.trace"
    for item in args.set:
        key, _, value = item.partition("=")
        env[key] = value
    return env


def main():
    split = sys.argv.index("--")
    parser = argparse.ArgumentParser()
    parser.add_argument("name")
    parser.add_argument("target", choices=["wh", "bh", "card"])
    parser.add_argument("--trace", action="store_true")
    parser.add_argument("--set", action="append", default=[])
    parser.add_argument("--timeout", type=float, default=300)
    parser.add_argument("--out", default=f"{ENV}/runs/misc")
    args = parser.parse_args(sys.argv[1:split])
    command = sys.argv[split + 1 :]
    out = os.path.abspath(args.out)
    os.makedirs(out, exist_ok=True)
    shutil.rmtree(f"{out}/{args.name}.cache", ignore_errors=True)
    os.makedirs(f"{out}/{args.name}.cache")
    if os.path.exists(f"{out}/{args.name}.trace"):
        os.remove(f"{out}/{args.name}.trace")
    lock = open(f"{ENV}/device.lock", "w") if args.target == "card" else None
    if lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
    start = time.perf_counter()
    with open(f"{out}/{args.name}.log", "w") as log:
        child = subprocess.Popen(
            command,
            stdout=log,
            stderr=subprocess.STDOUT,
            env=environment(args, out),
            cwd=f"{ENV}/tt-metal",
            start_new_session=True,
        )
        timed_out, usage = False, None
        while True:
            pid, status, usage = os.wait4(child.pid, os.WNOHANG)
            if pid:
                break
            if time.perf_counter() - start > args.timeout:
                timed_out = True
                os.killpg(child.pid, signal.SIGKILL)
                _, status, usage = os.wait4(child.pid, 0)
                break
            time.sleep(0.02)
    child.returncode = os.waitstatus_to_exitcode(status)
    record = {
        "name": args.name,
        "target": args.target,
        "traced": args.trace,
        "set": args.set,
        "command": command,
        "exit": child.returncode,
        "timed_out": timed_out,
        "seconds": round(time.perf_counter() - start, 3),
        "cpu_seconds": round(usage.ru_utime + usage.ru_stime, 3),
        "max_rss_kib": usage.ru_maxrss,
    }
    json.dump(record, open(f"{out}/{args.name}.json", "w"), indent=1)
    print(
        f"{args.name} {args.target} exit={child.returncode} "
        f"timed_out={timed_out} {record['seconds']}s"
    )


if __name__ == "__main__":
    main()
