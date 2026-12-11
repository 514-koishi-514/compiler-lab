# SysY Compiler

![C++](https://img.shields.io/badge/C%2B%2B-17-00599C?logo=cplusplus&logoColor=white)
![CMake](https://img.shields.io/badge/CMake-3.18+-064F8C?logo=cmake&logoColor=white)
![LLVM](https://img.shields.io/badge/LLVM%2FClang-14+-262D3A?logo=llvm&logoColor=white)
![UASM](https://img.shields.io/badge/UASM-2.57-5C5C5C)
![Python](https://img.shields.io/badge/Python-3.8+-3776AB?logo=python&logoColor=white)
![Tests](https://img.shields.io/badge/tests-100%2F100%20passing-4c1)

清华大学软件学院 2026 秋《汇编与编译原理》期末大作业：基于 C++17 与 ANTLR4 实现的 **SysY → LLVM IR → 32 位 x86 MASM 汇编** 完整编译器。

---

## 环境要求

### 1. 基础构建与 Lab 1（LLVM IR）
- **OS**：Linux（推荐 Ubuntu 22.04，与 GradeScope 评测环境一致）
- **编译器与构建**：`g++` / `clang++`（支持 C++17）、`cmake >= 3.18`、`ninja-build`
- **IR 校验与运行**：`clang-14`（或更高版本 `clang`）、`opt-14`（或 `opt`）、`python3`
- **代码格式检查**：`clang-format-14`（遵循仓库 [.clang-format](.clang-format)）
- **重新生成词法/语法分析器（可选）**：`java`（JDK 11+，配合自带 `lib/antlr-4.13.1-complete.jar`）

Ubuntu 22.04 一键安装：
```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build clang-14 llvm-14 clang-format-14 python3
```

### 2. Lab 2（32 位 x86 MASM 汇编与运行）
- **汇编器**：[UASM 2.57](https://github.com/Terraspace/UASM/releases/tag/v2.57r)（支持 `-coff` / `-elf`）
- **运行方式（二选一）**：
  - **GradeScope 同款（MinGW-w64 + Wine）**：`gcc-mingw-w64-i686`、`wine`、`wine32:i386`、`xvfb`
  - **Linux 原生快速测试（ELF 模式）**：支持 32 位链接的 `gcc -m32`（`run-asm-test.py` 会先用 `uasm -coff` 校验 COFF 汇编语法，再用 `uasm -elf` + `gcc -m32` 原生执行）

---

## 整体架构

```text
SysY (.sy)
  │  ANTLR4 Lexer / Parser (grammar/)
  ▼
Parse Tree
  │  SymbolTable + ConstEvaluator + InitValFlattener + IRGenVisitor (src/frontend/)
  ▼
In-Memory LLVM IR (src/ir/: Module / Function / BasicBlock / Instruction / IRBuilder / Def-Use)
  │  PassManager (src/opt/: DCE -> Mem2Reg SSA -> ConstFold + DCE 迭代)
  ▼
Optimized SSA IR ──────────────────────────────► -emit-llvm <output.ll> (LLVM 14 兼容)
  │
  │  CodeGen (指令选择 + 临界边拆分与环安全 Phi 消解 + Win32 4KB 栈探测)
  │  -> RegAlloc (数据流活跃分析 + 线性扫描寄存器分配)
  │  -> Peephole (窥孔优化)
  │  -> MasmEmitter (.data 零压缩 / .data? BSS / cdecl)
  ▼
32-bit x86 MASM (.asm) ────────────────────────► -S <output.asm> (UASM 2.57 COFF 兼容)
```

### 目录结构

```text
.
├── grammar/                 # ANTLR4 SysY 词法与语法定义
├── lib/                     # antlr-4.13.1-complete.jar
├── third_party/             # 内置 antlr4-runtime（唯一允许的第三方依赖）
├── src/
│   ├── main.cpp             # CLI 入口与编译流水线编排
│   ├── antlr/               # ANTLR4 生成代码（make antlr 生成）
│   ├── ir/                  # 内存态 LLVM IR 对象模型、类型系统、Def-Use 与 IRBuilder
│   ├── frontend/            # 作用域符号表、编译期常量求值、数组初始化展平、IR 生成
│   ├── opt/                 # 机器无关优化 Pass（Mem2Reg、ConstFold、DCE）
│   └── backend/             # 32 位 x86 MachineIR、指令选择、寄存器分配、窥孔优化与 MASM 输出
├── test/
│   ├── integration/
│   │   ├── run-test.py      # Lab 1 自动化测试脚本（opt verify + clang + 运行比对）
│   │   └── run-asm-test.py  # Lab 2 自动化测试脚本（UASM COFF 校验 + ELF/MinGW-Wine 运行）
│   └── resources/           # 100 个公开功能用例与 sylib / sylib32 运行库
└── tools/package.py         # GradeScope 提交打包脚本
```

---

## 快速开始

### 编译编译器

```bash
make compiler
```

产物位于 `build/compiler`。如需修改 `.g4` 后重新生成解析器，先执行 `make antlr`。

### 命令行用法

```bash
# 生成 LLVM IR (Lab 1)
./build/compiler input.sy -emit-llvm output.ll

# 生成 32 位 x86 MASM 汇编 (Lab 2)
./build/compiler input.sy -S output.asm

# 单次调用同时输出 LLVM IR 与 MASM 汇编
./build/compiler input.sy -emit-llvm output.ll -S output.asm
```

### 运行测试

```bash
# Lab 1：运行全部 100 个功能测试用例（LLVM IR 校验 + Clang 编译执行）
make test

# Lab 2：运行全部 100 个功能测试用例（UASM 2.57 COFF 校验 + 32 位执行）
python3 test/integration/run-asm-test.py

# 若已安装 MinGW-w64 与 Wine，可显式指定 GradeScope 同款流水线
python3 test/integration/run-asm-test.py --mode mingw-wine
```

### 代码格式检查与提交打包

```bash
# 检查代码风格（未通过会在 OJ 额外扣 20 分）
make format-check

# 自动格式化（如系统命令名为 clang-format，可传 CLANG_FORMAT=clang-format）
make format

# 打包 GradeScope 提交文件（生成 project.zip，包含 CMakeLists.txt、src/、grammar/）
make package
```
