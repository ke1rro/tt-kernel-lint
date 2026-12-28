"""Compare a generated kernel with a partner that configures everything before each use.

If a thread executes the same instructions with the same configuration in both kernels,
no configuration was missing. A difference in the instructions shows that something was
missing. A difference in the configuration alone can be harmless.
"""

import shutil
import tempfile
from pathlib import Path

import device_code
import generate
import oracle

ROLE_OF = {"run": ("unpack", "math"), "sfpu": ("math",), "pack": ("pack",)}


def preparation(statement):
    """Return the calls that configure the hardware for a statement."""
    kind, *values = statement
    if kind == "run":
        name, a, b = values[:3]
        return [generate.formatting(name, a, b), ("init", name, a, b)]
    if kind == "sfpu":
        return [("sfpu_init", values[0])]
    return [("pack_format", values[1])]


def marked(statements, prepared):
    """Return the kernel with marks around the uses, and the use of each mark."""
    uses = [(p, s) for p, s in generate.walk(statements) if s[0] in ROLE_OF]
    for number, (path, statement) in reversed(list(enumerate(uses))):
        new = preparation(statement) if prepared else []
        new += [("text", device_code.mark(2 * number + 1)), statement]
        new += [("text", device_code.mark(2 * number + 2))]
        statements = generate.replace(statements, path, new)
    return statements, uses


def compare(statements, configuration, role, arguments, metal, sfpi, work):
    """Yield (path, visit, difference) for each use that the role executes.

    The difference is "instructions", "schedule" or a list of configuration registers,
    which is empty if there is none. "schedule" means that the compiler arranged an SFPU
    operation in another way, but the shared registers that it reads have the same
    values. `arguments` are the values of the runtime arguments.
    """
    arch, macros = configuration.split("-")
    runs = []
    for prepared in (False, True):
        kernel, uses = marked(statements, prepared)
        text, _ = generate.render(kernel)
        runs.append(
            device_code.run_kernel(
                arch,
                text,
                role,
                Path(metal),
                sfpi,
                macros == "on",
                work,
                formats=oracle.FORMATS,
                arguments=arguments,
            )
        )
    for number, (path, statement) in enumerate(uses):
        if role not in ROLE_OF[statement[0]]:
            continue
        marks = 2 * number + 1, 2 * number + 2
        pairs = zip(*(list(run.segments(*marks)) for run in runs))
        for visit, ((state, events), (state_wanted, wanted)) in enumerate(pairs):
            if events != wanted:
                same = statement[0] == "sfpu" and inputs(events) == inputs(wanted)
                yield path, visit, "schedule" if same else "instructions"
                continue
            keys = state.keys() | state_wanted.keys()
            yield path, visit, sorted(
                map(str, (k for k in keys if state.get(k) != state_wanted.get(k)))
            )


def inputs(events):
    """Return the values that a use reads from shared registers."""
    return {pair for event in events if event[0] == "insn" for pair in event[2]}


def compiles(statements, configuration, role, metal, sfpi, work):
    """Return whether SFPI GCC accepts a kernel."""
    arch, macros = configuration.split("-")
    directory = Path(tempfile.mkdtemp(dir=work))
    try:
        text, _ = generate.render(statements)
        log = device_code.write_context(
            arch, directory, text, Path(metal), sfpi, macros == "on", oracle.FORMATS
        )
        device_code.compile_role(log, role, sfpi)
    except device_code.CompileError:
        return False
    finally:
        shutil.rmtree(directory)
    return True
