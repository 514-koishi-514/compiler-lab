# MASM backend audit

## A reproduced LLVM pass and MASM failure

A nonrecursive function can exhaust a 16 MiB stack using only arrays smaller than 64 KiB. The old backend decided whether to use static storage for each array independently. It hoisted all the other objects into one frame, then probed the entire frame on entry.

The reproducer initializes a global `enabled` to zero. Inside `if (enabled)` it repeats this statement 257 times, and after the conditional it returns 42.

```c
{ int a[16383]; putarray(0, a); }
```

Each object occupies 65,532 bytes. The conditional keeps all calls and array accesses off the executed path. Clang 23 at `-O0` returned 42 with Linux stack limits of both 8 MiB and 16 MiB. The original MASM unconditionally probed 16,842,736 bytes. The fault occurred before the branch or any call to `putarray`.

| QEMU i386 stack | Original linked PE32 code | Patched linked PE32 code |
|---|---:|---:|
| 2 MiB | SIGSEGV | 42 |
| 16 MiB | SIGSEGV | 42 |
| 32 MiB | 42 | 42 |

The backend now budgets the **sum** of local array bytes in each eligible function. The reproducer keeps one array in its frame and gives 256 separate symbols to the rest. Its final probe covers 65,532 bytes. Direct and mutual recursion still require per-activation storage, and explicit initializers still execute at the source declaration. The budget applies to local arrays. Arguments, spills and callee saves have separate space requirements.

On a host where the assembly runner selects QEMU, these commands exercise the 16 MiB limit.

```sh
cases=$(mktemp -d)
python3 test/backend/generate-aggregate-frame-case.py "$cases"
QEMU_STACK_SIZE=16777216 python3 test/integration/run-asm-test.py --mode elf --test-dir "$cases"
```

The same generated directory works with `--mode mingw-wine`, whose linker command specifies a 16 MiB stack. The independent PE32 check used UASM 2.57 COFF objects, the course entry-symbol rename, LLD, and the linked PE sections mapped at their linked addresses for QEMU execution. It exercised the linked machine instructions and relocations with a cdecl test runtime. Native Wine execution was blocked on this host. The original hidden input and its failure stage are unknown.

## Two byte-level discrepancies in the local LLVM runner

* With source `int main() { return getch(); }` and input bytes `0d 0a`, the previous LLVM runner supplied only `0a` and reported exit 10. The assembly runner supplied both bytes and reported 13. Both runners now report 13.
* With source `int main() { putch(255); return 0; }`, the previous LLVM runner raised `UnicodeDecodeError` while reading stdout. Both runners now handle byte `ff` and exit 0.

The change preserves stdin bytes and uses the existing line-comparison rules on output. The integration scripts and runtime are outside the submission archive. The checked-in C runtimes both leave failed `scanf` reads unchecked, so tests that depend on a specific return value from `getch()` after EOF lack a reliable cross-target oracle. All byte comparisons above used successful reads.

## Backend checks

| Area | Coverage and outcome |
|---|---|
| Register and spill assignment | 1,264,160 cases. Enumerated four intervals on three positions, each pair of available physical registers and their fixed masks. Includes 20,000 additional seeded cases. Zero overlaps with fixed registers, assigned registers or another live value sharing a spill slot. |
| Liveness | All 512 directed three-block graphs, including self-edges and empty blocks, across six instruction shapes per block. An independent backwards fixed-point solver agreed on all 110,592 cases. |
| Spill rewrite | 127,456 instruction, register-home, live-mask and seed combinations. Of these, 3,380 needed to borrow occupied registers. Operand use/def, observable memory, flags and live registers agreed with the model, including aliased operands and spilled address indices. |
| Phi copies | All 5,063,360 source maps with one through seven destinations, with each source drawn from the destinations, an outside register or an immediate. Sequential execution matched simultaneous assignment, including cycles and fan-out. |
| Peephole | All five-instruction sequences over 14 instruction forms, two endings and four initial states. All 4,302,592 comparisons preserved data and the selected successor. The flag consumer in this bounded model tests equality. |
| End-to-end lowering | 24 generated modules containing 192 pressure-heavy functions, tested with six inputs per module. Directed cases covered sliced multidimensional arrays, negative interior indices, nested loops, break/continue, recursion, empty branches, nonfused comparisons, calls between GEP and store, and large argument lists. No LLVM/MASM output or exit mismatch. |
| Signed arithmetic | Compared 119,280 arithmetic results across 70 signed immediates and 284 dividends. Additional checks covered six signed comparison predicates. Defined inputs included `INT_MIN` in both operand positions. |
| UASM and COFF | Checked exact contents of 1,211,102 initialized words, a last-word access in a 256 MiB + 4 B BSS object, 10,000 functions and globals, 1,100 arguments, a forward branch spanning 1.2 MB and relocation counts around 65,535. The linked code produced the expected results. |
| CLI and I/O | Separate and combined compiler invocations produced byte-identical target outputs on all 100 public programs. A 1 MiB binary echo covering every byte value matched in full, with comparable elapsed times under QEMU. |

`BasicBlock::insert` enforces the Phi prefix and entry-only allocas. The frontend creates fresh loop headers, so a loop back-edge cannot enter the function entry. The eight-round simplifier limit can leave ordinary valid IR. Direct IR tests exercised constant branches, identical successors with Phis and zero-use comparisons. Signed comparisons either feed an adjacent branch or materialize a zero-extended AL value. Neither path depends on flags crossing a block boundary.

The allocator and copy/peephole checkers are in `test/backend/`. Each C++ file includes its build and run command. Counts describe the stated bounded models.

## Runtime measurements

The address-lowering change encodes a displacement and scaled index in a load or store when it is the GEP's sole use in the same block. It materializes intermediate addresses for additional dynamic dimensions and produces ordinary pointer values for escaping addresses. A global access such as `a[i]` can now use `DWORD PTR [g_0 + ecx*4]` directly.

Median elapsed milliseconds over five measured runs per executable, with one warm-up and rotating execution order. All four executables returned identical output and status per kernel. Both Clang levels compiled the same emitted IR for i686. All variants used the same integer runtime and QEMU i386 11.1.4. The timings include process startup.

| Kernel | Original MASM | Patched MASM | Clang 23 -O0 | Clang 23 -O2 |
|---|---:|---:|---:|---:|
| Matrix multiplication | 224.4 | 224.0 | 256.8 | 126.2 |
| Constant division and modulo | 115.1 | 115.7 | 118.3 | 85.3 |
| High register pressure | 84.5 | 83.8 | 166.7 | 50.8 |
| Sieve | 61.1 | 62.6 | 61.5 | 48.7 |
| Insertion sort | 103.7 | 102.3 | 107.5 | 91.5 |
| Two-dimensional dynamic programming | 133.3 | 138.4 | 128.1 | 159.6 |
| Trial factorization | 172.4 | 172.5 | 171.1 | 111.4 |
| Integer FFT-style butterfly | 153.3 | 124.6 | 119.2 | 64.9 |

The butterfly improved by 19%. The dynamic-programming kernel took about 4% longer. These measurements support the address-folding change for the butterfly workload. Establishing a grader timeout would require timing data from its environment.

```sh
python3 test/backend/benchmark.py --runner qemu-i386
```

Pass `--baseline /path/to/previous/compiler` to include an earlier binary. The script also checks that both compilers emit identical benchmark IR.
