#!/usr/bin/env python3
"""Check or install what the host-side workflow of tt-kernel-lint needs.

usage: setup.py [--check] [--prefix DIR] [--metal DIR] [--sfpi DIR] [--no-packages]

The parts are LLVM and Clang 20, CMake 4, Ninja, the TT-Metal tree at the revision of
the submodule, and SFPI 7.90.0. No device, driver or TT-Metal build is needed.

With --check the script only reports what it finds. The exit status is 0 if every part
is there and 1 otherwise. Without it, missing parts are installed and present ones are
left alone, so the script can run again at any time:

  LLVM, Clang   Debian and Ubuntu packages of apt.llvm.org, with the zlib and zstd
                headers. Needs root or sudo. --no-packages leaves this part to you
  CMake, Ninja  Python packages in .venv, which ./setup.sh shares
  TT-Metal      the submodule, without its history
  SFPI          the release archive, checked against the SHA-256 in scripts/compat, in
                DIR/sfpi-7.90.0. --prefix defaults to env/ in this checkout

--metal and --sfpi, or TTKL_TT_METAL_ROOT and TTKL_SFPI_ROOT, name existing trees. The
script checks them but does not change them. ./setup.sh installs the formatters and
hooks.
"""

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))

import check_sfpi  # noqa: E402

LLVM = "20"
LLVM_PACKAGES = (f"clang-{LLVM}", f"llvm-{LLVM}-dev", f"libclang-{LLVM}-dev")
LINKED_PACKAGES = ("zlib1g-dev", "libzstd-dev", "g++")
LINKED_HEADERS = ("zlib.h", "zstd.h")
LLVM_KEY_URL = "https://apt.llvm.org/llvm-snapshot.gpg.key"
LLVM_KEY_SHA256 = "8b2a587ffd672c4687e7581dad4b2f6c1bb2ad6b480cd9771ba2ff48e0b8c75d"
PYTHON_TOOLS = ("cmake==4.2.3", "ninja==1.13.0")
CMAKE_MINIMUM = (4, 0)
TOOLS = ROOT / ".venv/bin"


class Missing(Exception):
    """A part is absent or has the wrong version."""


def output_of(*command):
    """Return the output of a command, or raise Missing if it cannot run."""
    try:
        child = subprocess.run(command, capture_output=True, text=True, check=True)
    except (OSError, subprocess.CalledProcessError) as error:
        raise Missing(f"cannot run {command[0]}") from error
    return child.stdout.strip()


def find_llvm():
    version = output_of(f"llvm-config-{LLVM}", "--version")
    if version.split(".")[0] != LLVM:
        raise Missing(f"llvm-config-{LLVM} is version {version}")
    compiler = output_of(f"clang++-{LLVM}", "--version").splitlines()[0]
    cmake = Path(output_of(f"llvm-config-{LLVM}", "--cmakedir")).parent
    for name in ("llvm/LLVMConfig.cmake", "clang/ClangConfig.cmake"):
        if not (cmake / name).is_file():
            raise Missing(f"{cmake / name} does not exist")
    for header in LINKED_HEADERS:
        source = f"#include <{header}>\n#include <vector>\n"
        child = subprocess.run(
            [f"clang++-{LLVM}", "-fsyntax-only", "-x", "c++", "-"],
            input=source,
            capture_output=True,
            text=True,
        )
        if child.returncode != 0:
            raise Missing(f"{header} or the C++ library, which LLVM needs")
    return f"{version} in {cmake}, {compiler}"


def find_tool(name):
    """Prefer the tool in .venv to the one in PATH."""
    path = TOOLS / name
    return str(path) if path.is_file() else shutil.which(name) or name


def find_cmake():
    path = find_tool("cmake")
    version = output_of(path, "--version").split()[2]
    if tuple(map(int, version.split(".")[:2])) < CMAKE_MINIMUM:
        raise Missing(f"{path} is version {version}, 4.0 is needed")
    return f"{version}, {path}"


def find_ninja():
    path = find_tool("ninja")
    return f"{output_of(path, '--version')}, {path}"


def metal_revision():
    """Return the TT-Metal commit that this checkout names for its submodule."""
    return output_of("git", "-C", str(ROOT), "rev-parse", "HEAD:tt-metal")


def find_metal(metal):
    if not (metal / "tt_metal/hw/firmware/src/tt-1xx/trisck.cc").is_file():
        raise Missing(f"{metal} is not a TT-Metal tree")
    if not (metal / ".git").exists():
        raise Missing(f"{metal} has no Git data to check the revision")
    revision = output_of("git", "-C", str(metal), "rev-parse", "HEAD")
    if revision != metal_revision():
        raise Missing(f"{metal} is at {revision}, not {metal_revision()}")
    return f"{revision}, {metal}"


def find_sfpi(metal, sfpi):
    """Check the compiler, and every header against its pinned hash."""
    spec = json.loads(check_sfpi.SPEC.read_text())
    try:
        report = check_sfpi.verify(metal, sfpi, spec)
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        raise Missing(str(error)) from error
    return f"{report['version']} build {report['build']}, {sfpi}"


def privileged(*command):
    """Run a command as root, with sudo if this process is not root."""
    prefix = [] if os.geteuid() == 0 else ["sudo"]
    if prefix and shutil.which("sudo") is None:
        raise SystemExit(f"root is needed for: {' '.join(command)}")
    subprocess.run([*prefix, *command], check=True)


def download(url, sha256, target):
    """Fetch a file and remove it again if its hash is not the expected one."""
    print(f"  downloading {url}", flush=True)
    with urllib.request.urlopen(url) as response, target.open("wb") as stream:
        shutil.copyfileobj(response, stream)
    digest = hashlib.sha256()
    with target.open("rb") as stream:
        while block := stream.read(1 << 20):
            digest.update(block)
    if digest.hexdigest() != sha256:
        target.unlink()
        raise SystemExit(f"{url}: SHA-256 {digest.hexdigest()}, expected {sha256}")


def install_llvm():
    release = dict(
        re.findall(r'^(\w+)="?([^"\n]*)"?$', Path("/etc/os-release").read_text(), re.M)
    )
    codename = release.get("VERSION_CODENAME")
    if not codename or shutil.which("apt-get") is None:
        raise SystemExit(
            f"install LLVM {LLVM} with your package manager: "
            + " ".join((*LLVM_PACKAGES, *LINKED_PACKAGES))
        )
    with tempfile.TemporaryDirectory() as directory:
        key, source = Path(directory, "llvm.asc"), Path(directory, "llvm.list")
        download(LLVM_KEY_URL, LLVM_KEY_SHA256, key)
        keyring = f"/etc/apt/keyrings/ttkl-llvm-{LLVM}.asc"
        source.write_text(
            f"deb [signed-by={keyring}] http://apt.llvm.org/{codename}/ "
            f"llvm-toolchain-{codename}-{LLVM} main\n"
        )
        listed = f"/etc/apt/sources.list.d/ttkl-llvm-{LLVM}.list"
        privileged("install", "-D", "-m", "644", str(key), keyring)
        privileged("install", "-D", "-m", "644", str(source), listed)
    privileged("apt-get", "update")
    packages = (*LLVM_PACKAGES, *LINKED_PACKAGES)
    privileged("apt-get", "install", "-y", "--no-install-recommends", *packages)


def install_python_tools():
    python = TOOLS / "python"
    if not python.exists():
        subprocess.run([sys.executable, "-m", "venv", str(ROOT / ".venv")], check=True)
    subprocess.run([str(python), "-m", "pip", "install", *PYTHON_TOOLS], check=True)


def install_metal():
    command = ["submodule", "update", "--init", "--depth", "1", "tt-metal"]
    subprocess.run(["git", "-C", str(ROOT), *command], check=True)


def install_sfpi(target):
    """Unpack the release beside `target` and move it there when it is complete."""
    if target.exists():
        raise SystemExit(f"{target} is not the pinned release, move it away first")
    manifest = json.loads(check_sfpi.SPEC.read_text())["manifest"]
    machine = {"x86_64": "x86_64", "aarch64": "aarch64"}.get(platform.machine())
    if machine is None:
        raise SystemExit(f"SFPI has no release for {platform.machine()}")
    version = manifest["sfpi_version"]
    name = f"sfpi_{version}_{machine}_debian.txz"
    url = f"{manifest['sfpi_repo']}/releases/download/{version}/{name}"
    target.parent.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target.parent.parent) as directory:
        archive, stage = Path(directory, name), Path(directory, "stage")
        download(url, manifest[f"sfpi_{machine}_debian_txz_hash"], archive)
        with tarfile.open(archive) as contents:
            contents.extractall(stage, filter="data")
        target.parent.mkdir(exist_ok=True)
        (stage / "sfpi").rename(target)


def report(name, find):
    try:
        print(f"ok       {name:9} {find()}")
        return True
    except Missing as problem:
        print(f"missing  {name:9} {problem}")
        return False


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--no-packages", action="store_true")
    parser.add_argument("--prefix", type=Path, default=ROOT / "env")
    parser.add_argument("--metal", default=os.environ.get("TTKL_TT_METAL_ROOT"))
    parser.add_argument("--sfpi", default=os.environ.get("TTKL_SFPI_ROOT"))
    args = parser.parse_args()
    metal = Path(args.metal or ROOT / "tt-metal").resolve()
    sfpi = Path(args.sfpi or args.prefix / "sfpi-7.90.0/sfpi").resolve()

    def refuse(name):
        raise SystemExit(f"{name}: fix the tree you named or leave the option out")

    parts = (
        ("LLVM", find_llvm, None if args.no_packages else install_llvm),
        ("CMake", find_cmake, install_python_tools),
        ("Ninja", find_ninja, install_python_tools),
        (
            "TT-Metal",
            lambda: find_metal(metal),
            (lambda: refuse("--metal")) if args.metal else install_metal,
        ),
        (
            "SFPI",
            lambda: find_sfpi(metal, sfpi),
            (lambda: refuse("--sfpi")) if args.sfpi else lambda: install_sfpi(sfpi),
        ),
    )
    complete = True
    for name, find, install in parts:
        found = report(name, find)
        if not found and not args.check and install is not None:
            install()
            found = report(name, find)
        complete = complete and found
    if complete:
        print(f"\nexport TTKL_TT_METAL_ROOT={metal}\nexport TTKL_SFPI_ROOT={sfpi}")
    return 0 if complete else 1


if __name__ == "__main__":
    sys.exit(main())
