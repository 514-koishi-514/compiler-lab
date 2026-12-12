#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace sysy::backend {

enum class PhysReg { EAX, ECX, EDX, EBX, ESI, EDI, EBP, ESP };

// Physical and virtual register numbers occupy separate namespaces.
struct MReg {
  bool isVirtual = false;
  uint32_t id = 0;

  static MReg phys(PhysReg r) { return {false, static_cast<uint32_t>(r)}; }
  static MReg virt(uint32_t id) { return {true, id}; }
  bool operator==(MReg other) const {
    return isVirtual == other.isVirtual && id == other.id;
  }
};

bool isAddressScale(uint32_t scale);

enum class OperandKind {
  PhysicalReg,
  VirtualReg,
  Imm32,
  StackSlot,
  Mem,
  Label,
  GlobalAddr,
  GlobalMem
};

// GlobalAddr denotes a symbol's address. GlobalMem reads or writes its storage
// and can include the same scaled index and displacement as a register base.
struct MOperand {
  OperandKind kind;
  MReg reg{};                  // Register operand or memory base.
  std::optional<MReg> index{}; // Optional scaled memory index.
  int scale = 1;
  int32_t value = 0; // Immediate or signed displacement.
  std::string symbol{};

  static MOperand physical(PhysReg r);
  static MOperand virt(uint32_t id);
  static MOperand imm(int32_t value);

  // Negative offsets are relative to the frame area below callee saves.
  // Positive offsets refer directly to incoming arguments above EBP.
  static MOperand stack(int32_t offset);

  static MOperand mem(MReg base, int32_t disp = 0,
                      std::optional<MReg> index = {}, int scale = 1);
  static MOperand label(std::string name);
  static MOperand globalAddr(std::string name);
  static MOperand globalMem(std::string name, int32_t disp = 0,
                            std::optional<MReg> index = {}, int scale = 1);

  bool isReg() const;
  bool isMemory() const;
  bool operator==(const MOperand &other) const;
};

enum class MOpcode {
  Mov,
  Lea,
  Add,
  Sub,
  Imul,
  Cdq,
  Idiv,
  Neg,
  And,
  Xor,
  Shl,
  Shr,
  Sar,
  Cmp,
  Test,
  SetCC,
  Movzx,
  Cmov,
  Jmp,
  Jcc,
  Push,
  Pop,
  Call,
  Ret,
  Comment
};

enum class Cond { E, NE, L, LE, G, GE };

// Instructions use x86 destination-first order. Liveness also sees implicit
// registers, including AL (tracked as EAX) for the SetCC / Movzx pair.
struct MInst {
  MOpcode op;
  std::vector<MOperand> operands{};
  Cond cond = Cond::E;
  bool returnsValue = false; // Ret reads EAX when returning a value.

  bool readsOperand(size_t i) const;
  bool writesOperand(size_t i) const;
  std::vector<MReg> uses() const;
  std::vector<MReg> defs() const;
};

struct MBasicBlock {
  std::string label;
  std::vector<MInst> insts{};
  std::vector<size_t> successors{}; // Indices in MFunction::blocks.
};

// Lowering and allocation share a single frame for locals and spill slots.
// The emitter accounts for callee saves once allocation has finished.
struct MFunction {
  std::string name;
  std::vector<MBasicBlock> blocks{};
  uint32_t vregCount = 0;
  int32_t frameSize = 0; // Bytes of local objects, spills and scratch saves.
  std::vector<PhysReg> savedRegs{};

  MOperand newVReg();
  MOperand allocateStack(size_t bytes);
};

struct MGlobal {
  std::string name;
  size_t elementCount;
  std::vector<int32_t> values{}; // Empty for zero-initialized storage.
};

// Owns the lowered x86 program, independent of the source IR.
struct MModule {
  std::vector<std::string> externs;
  std::vector<MGlobal> globals;
  std::vector<MFunction> functions;
};

} // namespace sysy::backend
