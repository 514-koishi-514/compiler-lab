#include "Peephole.h"
#include "MachineIR.h"

#include <utility>
#include <vector>

namespace sysy::backend {
namespace {

bool overwritesFlags(const MInst &inst) {
  switch (inst.op) {
  case MOpcode::Add:
  case MOpcode::Sub:
  case MOpcode::Imul:
  case MOpcode::Idiv:
  case MOpcode::Neg:
  case MOpcode::Xor:
  case MOpcode::Cmp:
  case MOpcode::Test:
  case MOpcode::Call:
    return true;
  case MOpcode::Shl:
  case MOpcode::Shr:
  case MOpcode::Sar:
    // A zero shift count preserves flags.
    return inst.operands[1].kind == OperandKind::Imm32 &&
           (inst.operands[1].value & 31) != 0;
  default:
    return false;
  }
}

bool isIdentityArithmetic(const MInst &inst) {
  return (inst.op == MOpcode::Add || inst.op == MOpcode::Sub) &&
         inst.operands[1].kind == OperandKind::Imm32 &&
         inst.operands[1].value == 0;
}

bool isSelfMove(const MInst &inst) {
  return inst.op == MOpcode::Mov && inst.operands[0].isReg() &&
         inst.operands[0] == inst.operands[1];
}

bool reloadsStore(const MInst &store, const MInst &load) {
  if (store.op != MOpcode::Mov || load.op != MOpcode::Mov)
    return false;
  return store.operands[0].kind == OperandKind::StackSlot &&
         store.operands[1].isReg() && load.operands[0] == store.operands[1] &&
         load.operands[1] == store.operands[0];
}

void removeNoOps(std::vector<MInst> &insts) {
  // Lowering produces and consumes comparison flags in the same basic block.
  // Scan backwards so arithmetic that supplies a condition is preserved.
  bool needsFlags = false;
  size_t write = insts.size();
  for (size_t i = insts.size(); i-- > 0;) {
    const auto &inst = insts[i];
    if (isSelfMove(inst) || (!needsFlags && isIdentityArithmetic(inst)))
      continue;
    if (inst.op == MOpcode::SetCC || inst.op == MOpcode::Jcc)
      needsFlags = true;
    else if (overwritesFlags(inst))
      needsFlags = false;
    --write;
    if (write != i)
      insts[write] = std::move(insts[i]);
  }
  insts.erase(insts.begin(), insts.begin() + write);
}

void removeRedundantReloads(std::vector<MInst> &insts) {
  // Compare against the surviving predecessor, so repeated reloads collapse.
  size_t kept = 0;
  for (size_t i = 0; i < insts.size(); ++i) {
    if (kept && reloadsStore(insts[kept - 1], insts[i]))
      continue;
    if (kept != i)
      insts[kept] = std::move(insts[i]);
    ++kept;
  }
  insts.resize(kept);
}

void simplify(MBasicBlock &block, const MBasicBlock *next) {
  auto &insts = block.insts;
  if (next && !insts.empty() && insts.back().op == MOpcode::Jmp &&
      insts.back().operands[0] == MOperand::label(next->label)) {
    insts.pop_back();
  }

  removeNoOps(insts);
  removeRedundantReloads(insts);
}

} // namespace

void Peephole::run(MModule &module) {
  for (auto &function : module.functions) {
    auto &blocks = function.blocks;
    for (size_t i = 0; i < blocks.size(); ++i)
      simplify(blocks[i], i + 1 < blocks.size() ? &blocks[i + 1] : nullptr);
  }
}

} // namespace sysy::backend
