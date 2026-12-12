#include "MasmEmitter.h"
#include "MachineIR.h"

#include <array>
#include <cstdint>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace sysy::backend {
namespace {

const char *name(MReg reg) {
  static constexpr std::array names = {"eax", "ecx", "edx", "ebx",
                                       "esi", "edi", "ebp", "esp"};
  static_assert(names.size() == static_cast<size_t>(PhysReg::ESP) + 1);
  if (reg.isVirtual)
    throw std::logic_error("unallocated virtual register");
  return names.at(reg.id);
}

const char *suffix(Cond condition) {
  static constexpr std::array names = {"e", "ne", "l", "le", "g", "ge"};
  static_assert(names.size() == static_cast<size_t>(Cond::GE) + 1);
  return names.at(static_cast<size_t>(condition));
}

const char *mnemonic(MOpcode op) {
  static constexpr std::array names = {
      "mov", "lea", "add",  "sub", "imul", "cdq",  "idiv", "neg",   "and",
      "xor", "shl", "shr",  "sar", "cmp",  "test", "set",  "movzx", "cmov",
      "jmp", "j",   "push", "pop", "call", "ret",  ";"};
  static_assert(names.size() == static_cast<size_t>(MOpcode::Comment) + 1);
  return names.at(static_cast<size_t>(op));
}

void writeMemory(std::ostream &out, std::string_view base, int64_t displacement,
                 std::optional<MReg> index = {}, int scale = 1) {
  out << '[' << base;
  if (index) {
    out << " + " << name(*index);
    if (scale != 1)
      out << '*' << scale;
  }
  if (displacement > 0)
    out << " + " << displacement;
  if (displacement < 0)
    out << " - " << -displacement;
  out << ']';
}

void writeOperand(std::ostream &out, const MOperand &operand, int savedBytes,
                  bool addressOnly) {
  if (operand.isMemory() && !addressOnly)
    out << "DWORD PTR ";
  switch (operand.kind) {
  case OperandKind::VirtualReg:
  case OperandKind::PhysicalReg:
    out << name(operand.reg);
    break;
  case OperandKind::Imm32:
    out << operand.value;
    break;
  case OperandKind::StackSlot: {
    int64_t offset = operand.value;
    if (offset < 0)
      offset -= savedBytes;
    writeMemory(out, "ebp", offset);
    break;
  }
  case OperandKind::Mem:
    writeMemory(out, name(operand.reg), operand.value, operand.index,
                operand.scale);
    break;
  case OperandKind::Label:
    out << operand.symbol;
    break;
  case OperandKind::GlobalAddr:
    out << "OFFSET " << operand.symbol;
    break;
  case OperandKind::GlobalMem:
    writeMemory(out, operand.symbol, operand.value, operand.index,
                operand.scale);
    break;
  }
}

// Touch each 4 KiB page so ESP never skips the Win32 stack guard. EAX is
// caller-saved and incoming arguments still reside above EBP.
void allocateFrame(std::ostream &out, const MFunction &function,
                   int savedBytes) {
  constexpr int pageSize = 4096;
  if (const int pages = function.frameSize / pageSize) {
    const std::string probe = "L_probe_" + function.name;
    out << "  mov eax, " << pages << '\n'
        << probe << ":\n  sub esp, " << pageSize << '\n'
        << "  test DWORD PTR [esp], eax\n"
        << "  dec eax\n  jnz " << probe << '\n';
  }
  if (const int tail = function.frameSize % pageSize) {
    out << "  sub esp, " << tail << '\n';
    // Include the saved registers when deciding whether to probe the tail.
    if (function.frameSize >= pageSize - savedBytes)
      out << "  test DWORD PTR [esp], eax\n";
  }
}

void writePrologue(std::ostream &out, const MFunction &function,
                   int savedBytes) {
  out << function.name << ":\n  push ebp\n  mov ebp, esp\n";
  for (PhysReg reg : function.savedRegs)
    out << "  push " << name(MReg::phys(reg)) << '\n';
  allocateFrame(out, function, savedBytes);
}

void writeEpilogue(std::ostream &out, const MFunction &function,
                   int savedBytes) {
  out << "  lea esp, ";
  writeMemory(out, "ebp", -savedBytes);
  out << '\n';
  for (auto it = function.savedRegs.rbegin(); it != function.savedRegs.rend();
       ++it)
    out << "  pop " << name(MReg::phys(*it)) << '\n';
  out << "  pop ebp\n  ret\n";
}

void writeInstruction(std::ostream &out, const MInst &inst, int savedBytes) {
  out << "  " << mnemonic(inst.op);
  if (inst.op == MOpcode::SetCC || inst.op == MOpcode::Cmov ||
      inst.op == MOpcode::Jcc)
    out << suffix(inst.cond);
  for (size_t i = 0; i < inst.operands.size(); ++i) {
    out << (i ? ", " : " ");
    writeOperand(out, inst.operands[i], savedBytes, inst.op == MOpcode::Lea);
  }
  // Some IA-32 registers have no low-byte alias. Always use AL for setcc.
  if (inst.op == MOpcode::SetCC)
    out << " al";
  if (inst.op == MOpcode::Movzx)
    out << ", al";
  out << '\n';
}

void writeFunction(std::ostream &out, const MFunction &function) {
  const int savedBytes = static_cast<int>(function.savedRegs.size()) * 4;
  writePrologue(out, function, savedBytes);
  for (const auto &block : function.blocks) {
    out << block.label << ":\n";
    for (const auto &inst : block.insts) {
      if (inst.op == MOpcode::Ret)
        writeEpilogue(out, function, savedBytes);
      else
        writeInstruction(out, inst, savedBytes);
    }
  }
}

void writeGlobal(std::ostream &out, const MGlobal &global) {
  out << "ALIGN 4\n" << global.name;
  if (global.values.empty()) {
    out << " dd " << global.elementCount << " dup (?)\n";
    return;
  }
  constexpr unsigned itemsPerLine = 16;
  unsigned items = 0;
  for (size_t i = 0; i < global.values.size();) {
    out << (items == 0 ? " dd " : ", ");
    if (global.values[i] == 0) {
      const size_t first = i++;
      while (i < global.values.size() && global.values[i] == 0)
        ++i;
      if (i - first > 1)
        out << i - first << " dup (0)";
      else
        out << '0';
    } else {
      out << global.values[i++];
    }
    if (++items == itemsPerLine || i == global.values.size()) {
      out << '\n';
      items = 0;
    }
  }
}

} // namespace

void MasmEmitter::emit(const MModule &module, std::ostream &out) {
  out << ".686p\n.model flat\noption casemap:none\n\n";
  for (const auto &external : module.externs)
    out << "EXTERN " << external << ":PROC\n";
  for (const auto &function : module.functions) {
    if (function.name == "_main")
      out << "PUBLIC _main\n";
  }
  out << "\n.data\n";
  for (const auto &global : module.globals) {
    if (!global.values.empty())
      writeGlobal(out, global);
  }
  out << "\n.data?\n";
  for (const auto &global : module.globals) {
    if (global.values.empty())
      writeGlobal(out, global);
  }
  out << "\n.code\n";
  for (const auto &function : module.functions) {
    writeFunction(out, function);
    out << '\n';
  }
  out << "END\n";
}

} // namespace sysy::backend
