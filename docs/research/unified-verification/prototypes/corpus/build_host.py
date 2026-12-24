"""Compile a one-file TT-Metal host program with the flags and libraries of the pinned
build.

usage: build_host.py SOURCE.cpp OUTPUT [extra compiler arguments]
The command lines are taken from the Ninja rule of the programming example
`eltwise_binary`."""

import re
import shlex
import subprocess
import sys

BUILD = "/home/user/ttkl-env/tt-metal/build_Release"
TARGET = "metal_example_eltwise_binary"


def main():
    source, output, extra = sys.argv[1], sys.argv[2], sys.argv[3:]
    lines = subprocess.run(
        ["ninja", "-C", BUILD, "-t", "commands", f"programming_examples/{TARGET}"],
        capture_output=True,
        text=True,
        check=True,
    ).stdout.splitlines()
    compile_line = next(
        x
        for x in lines
        if f"{TARGET}.dir/" in x
        and " -c " in x
        and "cmake_pch" not in x.split(" -c ")[1]
    )
    link_line = next(x for x in lines if f"-o programming_examples/{TARGET} " in x)
    args = shlex.split(compile_line)
    drop = {"-MF", "-MT", "-o", "-c"}
    flags, skip = [], False
    for arg in args:
        if skip:
            skip = False
        elif arg in drop:
            skip = True
        elif arg != "-MD":
            flags.append(arg)
    subprocess.run(
        [*flags, *extra, "-c", source, "-o", output + ".o"], cwd=BUILD, check=True
    )
    link = re.sub(r"^: && | && :$", "", link_line)
    link = re.sub(r"tt_metal/programming_examples/\S+\.o\b", output + ".o", link)
    link = re.sub(r"-Xlinker --dependency-file=\S+", "", link)
    link = link.replace(f"-o programming_examples/{TARGET}", f"-o {output}")
    subprocess.run(shlex.split(link), cwd=BUILD, check=True)


if __name__ == "__main__":
    main()
