#include "MachineIR.h"
#include <limits>
#include <stdexcept>
#include <utility>

namespace sysy::backend {

MOperand MOperand::physical(PhysReg r) {
  return {OperandKind::PhysicalReg, MReg::phys(r)};
}

MOperand MOperand::virt(uint32_t id) {
  return {OperandKind::VirtualReg, MReg::virt(id)};
}

MOperand MOperand::imm(int32_t value) {
  MOperand result{OperandKind::Imm32};
  result.value = value;
  return result;
}

MOperand MOperand::stack(int32_t offset) {
  MOperand result{OperandKind::StackSlot};
  result.value = offset;
  return result;
}

bool isAddressScale(uint32_t scale) {
  return scale == 1 || scale == 2 || scale == 4 || scale == 8;
}

MOperand MOperand::mem(MReg base, int32_t disp, std::optional<MReg> index,
                       int scale) {
  if (!isAddressScale(scale))
    throw std::invalid_argument("invalid memory index scale");
  return {OperandKind::Mem, base, index, scale, disp};
}

MOperand MOperand::label(std::string name) {
  MOperand result{OperandKind::Label};
  result.symbol = std::move(name);
  return result;
}

MOperand MOperand::globalAddr(std::string name) {
  MOperand result{OperandKind::GlobalAddr};
  result.symbol = std::move(name);
  return result;
}

MOperand MOperand::globalMem(std::string name, int32_t disp,
                             std::optional<MReg> index, int scale) {
  if (!isAddressScale(scale))
    throw std::invalid_argument("invalid memory index scale");
  MOperand result{OperandKind::GlobalMem, {}, index, scale, disp};
  result.symbol = std::move(name);
  return result;
}

bool MOperand::isReg() const {
  return kind == OperandKind::VirtualReg || kind == OperandKind::PhysicalReg;
}

bool MOperand::isMemory() const {
  return kind == OperandKind::Mem || kind == OperandKind::StackSlot ||
         kind == OperandKind::GlobalMem;
}

bool MOperand::operator==(const MOperand &other) const {
  return kind == other.kind && reg == other.reg && index == other.index &&
         scale == other.scale && value == other.value && symbol == other.symbol;
}

bool MInst::writesOperand(size_t i) const {
  if (i != 0)
    return false;
  switch (op) {
  case MOpcode::Mov:
  case MOpcode::Lea:
  case MOpcode::Add:
  case MOpcode::Sub:
  case MOpcode::Imul:
  case MOpcode::Neg:
  case MOpcode::Xor:
  case MOpcode::Shl:
  case MOpcode::Shr:
  case MOpcode::Sar:
  case MOpcode::Movzx:
  case MOpcode::Pop:
    return true;
  default:
    return false;
  }
}

bool MInst::readsOperand(size_t i) const {
  switch (op) {
  case MOpcode::Mov:
    return i == 1;
  case MOpcode::Imul:
    return operands.size() == 2 || i != 0;
  case MOpcode::Add:
  case MOpcode::Sub:
  case MOpcode::Neg:
  case MOpcode::Xor:
  case MOpcode::Shl:
  case MOpcode::Shr:
  case MOpcode::Sar:
  case MOpcode::Cmp:
  case MOpcode::Test:
  case MOpcode::Idiv:
  case MOpcode::Push:
  case MOpcode::Call:
  case MOpcode::Jmp:
    return true;
  default:
    return false;
  }
}

std::vector<MReg> MInst::uses() const {
  std::vector<MReg> regs;
  for (size_t i = 0; i < operands.size(); ++i) {
    const auto &operand = operands[i];
    if (operand.kind == OperandKind::StackSlot)
      regs.push_back(MReg::phys(PhysReg::EBP));
    if ((operand.isReg() && readsOperand(i)) ||
        operand.kind == OperandKind::Mem)
      regs.push_back(operand.reg);
    if (operand.index)
      regs.push_back(*operand.index);
  }
  switch (op) {
  case MOpcode::Idiv:
    regs.push_back(MReg::phys(PhysReg::EDX));
    [[fallthrough]];
  case MOpcode::Cdq:
  case MOpcode::Movzx:
    regs.push_back(MReg::phys(PhysReg::EAX));
    break;
  case MOpcode::Ret:
    if (returnsValue)
      regs.push_back(MReg::phys(PhysReg::EAX));
    [[fallthrough]];
  case MOpcode::Call:
  case MOpcode::Push:
  case MOpcode::Pop:
    regs.push_back(MReg::phys(PhysReg::ESP));
    break;
  default:
    break;
  }
  return regs;
}

std::vector<MReg> MInst::defs() const {
  std::vector<MReg> regs;
  if (!operands.empty() && writesOperand(0) && operands[0].isReg())
    regs.push_back(operands[0].reg);
  switch (op) {
  case MOpcode::Call:
    // The complete call returns with ESP restored. The return value (if
    // present) shares EAX with the normal cdecl caller-save clobbers.
    regs.push_back(MReg::phys(PhysReg::ECX));
    [[fallthrough]];
  case MOpcode::Idiv:
    regs.push_back(MReg::phys(PhysReg::EAX));
    [[fallthrough]];
  case MOpcode::Cdq:
    regs.push_back(MReg::phys(PhysReg::EDX));
    break;
  case MOpcode::SetCC:
    regs.push_back(MReg::phys(PhysReg::EAX));
    break;
  case MOpcode::Push:
  case MOpcode::Pop:
  case MOpcode::Ret:
    regs.push_back(MReg::phys(PhysReg::ESP));
    break;
  default:
    break;
  }
  return regs;
}

MOperand MFunction::newVReg() {
  if (vregCount == std::numeric_limits<uint32_t>::max())
    throw std::overflow_error("too many virtual registers");
  return MOperand::virt(vregCount++);
}

MOperand MFunction::allocateStack(size_t bytes) {
  const auto capacity = std::numeric_limits<int32_t>::max() - frameSize;
  if (!bytes || bytes > static_cast<size_t>(capacity & ~3))
    throw std::overflow_error("stack object exceeds x86 frame size");
  frameSize += static_cast<int32_t>((bytes + 3) & ~size_t(3));
  return MOperand::stack(-frameSize);
}

} // namespace sysy::backend
