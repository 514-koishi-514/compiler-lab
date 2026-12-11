"""Assemble each SysY test with GradeScope's COFF options and execute it."""

import argparse
import errno
import os
import shutil
import signal
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path
from tempfile import TemporaryDirectory
from time import perf_counter
from typing import Optional

ROOT = Path(__file__).resolve().parents[2]
RESOURCES = ROOT / "test" / "resources"
SYLIB32 = RESOURCES / "sylib32.c"


def require_tool(*candidates):
    for candidate in candidates:
        path = shutil.which(candidate)
        if path:
            return Path(path).resolve()
    raise RuntimeError(f"tool not found: {' or '.join(map(str, candidates))}")


@dataclass
class Toolchain:
    mode: str
    uasm: Path
    gcc: Path
    objcopy: Optional[Path] = None
    runner: Optional[Path] = None

    @classmethod
    def discover(cls, mode):
        uasm = require_tool("uasm", Path.home() / ".local/bin/uasm",
                            "/home/koishi/.local/bin/uasm")
        mingw = "i686-w64-mingw32-gcc"
        if mode == "auto":
            mode = "mingw-wine" if shutil.which(mingw) and shutil.which("wine") else "elf"
        if mode == "mingw-wine":
            return cls(mode, uasm, require_tool(mingw),
                       require_tool("i686-w64-mingw32-objcopy", "objcopy"),
                       require_tool("wine"))
        return cls(mode, uasm, require_tool("gcc"))


def run_stage(stage, command, artifacts, timeout=60):
    result = subprocess.run(command, cwd=artifacts, capture_output=True, timeout=timeout)
    if result.returncode != 0:
        diagnostics = (result.stdout + result.stderr).decode(errors="replace").strip()
        raise RuntimeError(f"{stage} exited with {result.returncode}\n{diagnostics}")


def build_runtime(tools, artifacts):
    runtime = artifacts / "sylib32.o"
    command = [tools.gcc, "-m32", "-mincoming-stack-boundary=2"]
    if tools.mode == "elf":
        # ELF uses undecorated C names. Export the Win32 cdecl names from the
        # same runtime source and provide the process entry wrapper on POSIX.
        shim = artifacts / "runtime.c"
        shim.write_text(
            '#include "sylib32.c"\n'
            "extern int _main(void);\n"
            "int main(void) { return (unsigned)_main() & 255; }\n"
        )
        for name in ("getint", "getch", "getarray", "putint", "putch", "putarray"):
            command.append(f"-D{name}=_{name}")
        command.extend(["-I", RESOURCES, shim])
    else:
        command.append(SYLIB32)
    run_stage("Runtime compiler", [*command, "-c", "-o", runtime], artifacts)
    return runtime


def select_elf_runner(tools, artifacts):
    # Probe once with a known-good program. A compiler regression in a SysY
    # test must always count as a test failure, including a fatal signal.
    source = artifacts / "probe.c"
    executable = artifacts / "probe"
    source.write_text("int main(void) { return 42; }\n")
    run_stage("ELF execution probe", [tools.gcc, "-m32", "-no-pie", source,
                                      "-o", executable], artifacts)
    try:
        result = subprocess.run([executable], cwd=artifacts, timeout=10)
        if result.returncode == 42:
            return
        if result.returncode != -signal.SIGSYS:
            raise RuntimeError(f"ELF execution probe exited with {result.returncode}")
    except OSError as exc:
        if exc.errno != errno.ENOEXEC:
            raise
    # Some Linux hosts disable the i386 ABI or filter 32-bit system calls.
    tools.runner = require_tool("qemu-i386")


def normalize_lines(data):
    # Preserve arbitrary bytes in diagnostics while using Lab 1's line rules.
    lines = [line.rstrip() for line in data.decode(errors="surrogateescape").splitlines()]
    while lines and not lines[-1]:
        lines.pop()
    return lines


def run_case(case, artifacts, args, tools, runtime):
    asm = artifacts / f"{case.stem}.asm"
    coff = artifacts / f"{case.stem}.obj"
    run_stage("Compiler", [args.compiler, case, "-S", asm], artifacts, args.compile_timeout)
    run_stage("UASM (COFF)", [tools.uasm, "-coff", f"-Fo{coff}", asm], artifacts)

    if tools.mode == "elf":
        obj = artifacts / f"{case.stem}.o"
        executable = artifacts / case.stem
        run_stage("UASM (ELF)", [tools.uasm, "-elf", f"-Fo{obj}", asm], artifacts)
        run_stage("Linker", [tools.gcc, "-m32", "-no-pie", obj, runtime, "-o", executable],
                  artifacts)
    else:
        obj = artifacts / f"{case.stem}.win.obj"
        executable = artifacts / f"{case.stem}.exe"
        run_stage("COFF entry rename", [tools.objcopy, "--redefine-sym",
                                        "_main=_bagel$entry", coff, obj], artifacts)
        run_stage("Linker", [tools.gcc, "-static", "-Xlinker", "--stack", "-Xlinker",
                             "16777216,16777216", obj, runtime, "-o", executable], artifacts)

    command = [tools.runner, executable] if tools.runner else [executable]
    input_file = case.with_suffix(".in")
    inputs = input_file.read_bytes() if input_file.exists() else b""
    result = subprocess.run(command, cwd=artifacts, input=inputs,
                            capture_output=True, timeout=60)
    if result.returncode < 0:
        raise RuntimeError(f"Program terminated by signal {-result.returncode}\n"
                           f"{result.stderr.decode(errors='replace').strip()}")
    output = result.stdout
    if output and not output.endswith(b"\n"):
        output += b"\n"
    actual = normalize_lines(output + str(result.returncode).encode())
    expected = normalize_lines(case.with_suffix(".out").read_bytes())
    if actual != expected:
        stderr = result.stderr.decode(errors="replace").strip()
        raise RuntimeError(f"expected {expected!r}, got {actual!r}" +
                           (f"\n{stderr}" if stderr else ""))


def run_suite(cases, artifacts, args, tools, runtime):
    color = args.color == "always" or (
        args.color == "auto" and sys.stdout.isatty() and not os.environ.get("NO_COLOR")
    )

    def report(label, message, ansi_code=32):
        if color:
            label = f"\033[{ansi_code}m{label}\033[0m"
        print(f"{label} {message}", flush=True)

    cases_dir = artifacts / "cases"
    cases_dir.mkdir()
    suite_start = perf_counter()
    failures = []
    execution = tools.mode
    if tools.mode == "elf":
        execution += f" via {tools.runner.name}" if tools.runner else " native"
    description = f"{len(cases)} assembly test(s) (COFF + {execution} execution)"
    report("[==========]", f"Running {description}")
    for case in cases:
        name = Path(case.parent.name) / case.name
        report("[ RUN      ]", name)
        case_start = perf_counter()
        try:
            # Keep each assembler invocation and its side files isolated.
            case_dir = cases_dir / case.stem
            case_dir.mkdir()
            run_case(case, case_dir, args, tools, runtime)
        except (OSError, RuntimeError, subprocess.TimeoutExpired) as exc:
            elapsed = (perf_counter() - case_start) * 1000
            failures.append(name)
            report("[  FAILED  ]", f"{name} ({elapsed:.0f} ms)", 31)
            for line in str(exc).splitlines():
                print(f"             {line}", flush=True)
        else:
            elapsed = (perf_counter() - case_start) * 1000
            report("[       OK ]", f"{name} ({elapsed:.0f} ms)")

    elapsed = (perf_counter() - suite_start) * 1000
    print()
    report("[==========]", f"Ran {description} ({elapsed:.0f} ms total)")
    report("[  PASSED  ]", f"{len(cases) - len(failures)}/{len(cases)} test(s)")
    if failures:
        report("[  FAILED  ]", f"{len(failures)}/{len(cases)} test(s)", 31)
        for name in failures:
            report("[  FAILED  ]", name, 31)
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, default=ROOT / "build" / "compiler")
    parser.add_argument("--mode", choices=("auto", "elf", "mingw-wine"), default="auto",
                        help="auto prefers MinGW + Wine; ELF runs natively on hosts "
                             "with i386 support and uses qemu-i386 if the ABI is disabled")
    parser.add_argument("--test-dir", type=Path, default=RESOURCES / "functional")
    parser.add_argument("--color", choices=("auto", "always", "never"), default="auto",
                        help="colorize status labels (default: auto on terminals without NO_COLOR)")
    parser.add_argument("--compile-timeout", type=int, default=180, metavar="SECONDS",
                        help="time limit per compiler invocation (default: %(default)s seconds)")
    args = parser.parse_args()
    if args.compile_timeout <= 0:
        parser.error("--compile-timeout must be positive")
    args.compiler = args.compiler.resolve()

    if not args.compiler.is_file():
        print(f"compiler not found: {args.compiler}", file=sys.stderr)
        return 1
    cases = sorted(args.test_dir.resolve().glob("*.sy"))
    if not cases:
        print("no test cases found", file=sys.stderr)
        return 1

    try:
        tools = Toolchain.discover(args.mode)
        with TemporaryDirectory(prefix="sysy-asm-") as temp:
            artifacts = Path(temp)
            runtime = build_runtime(tools, artifacts)
            if tools.mode == "elf":
                select_elf_runner(tools, artifacts)
            return run_suite(cases, artifacts, args, tools, runtime)
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as exc:
        print(exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
