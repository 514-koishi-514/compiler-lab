"""Compare SysY MASM and Clang code from the same IR on a 32-bit ELF runner."""

import argparse
from pathlib import Path
from statistics import median
import subprocess
from tempfile import TemporaryDirectory
from time import perf_counter

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
RUNTIME = ROOT / "test" / "resources" / "sylib32.c"
KERNELS = ("matrix", "modulo", "pressure", "sieve", "sort", "dp", "factor", "butterfly")


def build(command):
    subprocess.run(command, check=True, stdout=subprocess.DEVNULL)


def masm_binary(directory, compiler, label, runtime):
    asm = directory / (label + ".asm")
    ir = directory / (label + ".ll")
    obj = directory / (label + ".o")
    exe = directory / label
    build([compiler, HERE / "kernels.sy", "-S", asm, "-emit-llvm", ir])
    build(["uasm", "-coff", "-Fo" + str(obj.with_suffix(".obj")), asm])
    build(["uasm", "-elf", "-Fo" + str(obj), asm])
    # The ELF linker uses undecorated cdecl names for main and the six builtins.
    names = ("main", "getint", "getch", "getarray", "putint", "putch", "putarray")
    renames = ["--redefine-sym=_" + name + "=" + name for name in names]
    build(["objcopy", *renames, obj])
    build(["gcc", "-m32", "-no-pie", obj, runtime, "-o", exe])
    return exe, ir


def measure(binaries, runner):
    names = list(binaries)
    print("median milliseconds", *names, sep="\t")
    for number, kernel in enumerate(KERNELS):
        samples = {name: [] for name in names}
        expected = None
        for trial in range(6):
            # Rotate execution order. Exclude the first run of every binary.
            for i in range(len(names)):
                name = names[(i + trial) % len(names)]
                start = perf_counter()
                output = subprocess.run([*runner, binaries[name]], check=True,
                                        input=f"{number} 13\n".encode(),
                                        capture_output=True, timeout=60).stdout
                elapsed = perf_counter() - start
                if expected is None:
                    expected = output
                if output != expected:
                    raise RuntimeError(f"{kernel}/{name}: {output!r} differs from {expected!r}")
                if trial:
                    samples[name].append(elapsed * 1000)
        print(kernel, *(f"{median(samples[k]):.1f}" for k in names), sep="\t", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, default=ROOT / "build" / "compiler")
    parser.add_argument("--baseline", type=Path, help="optional earlier SysY compiler")
    parser.add_argument("--runner", help="use qemu-i386 on hosts without native i386 execution")
    args = parser.parse_args()
    with TemporaryDirectory() as temp:
        directory = Path(temp)
        runtime = directory / "runtime.o"
        build(["gcc", "-m32", "-mincoming-stack-boundary=2", "-O0", "-c",
               RUNTIME, "-o", runtime])
        binaries = {}
        if args.baseline:
            binaries["before"], old_ir = masm_binary(directory, args.baseline, "before", runtime)
        binaries["masm"], ir = masm_binary(directory, args.compiler, "masm", runtime)
        if args.baseline and old_ir.read_bytes() != ir.read_bytes():
            raise RuntimeError("Compilers emitted different IR for the benchmark")
        for opt in ("O0", "O2"):
            binaries[opt] = directory / opt
            build(["clang", "-m32", "-march=i686", "-no-pie", "-" + opt,
                   "-Wno-override-module", ir, runtime, "-o", binaries[opt]])
        measure(binaries, [args.runner] if args.runner else [])


if __name__ == "__main__":
    main()
