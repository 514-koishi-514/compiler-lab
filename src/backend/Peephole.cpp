#include "Peephole.h"
#include "MachineIR.h"

#include <stdexcept>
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
  case MOpcode::And:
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

bool copiesBack(const MInst &first, const MInst &second) {
  if (first.op != MOpcode::Mov || second.op != MOpcode::Mov)
    return false;
  const auto &dst = first.operands[0];
  const auto &src = first.operands[1];
  return src.isReg() && (dst.isReg() || dst.kind == OperandKind::StackSlot) &&
         second.operands[0] == src && second.operands[1] == dst;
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
    if (inst.op == MOpcode::SetCC || inst.op == MOpcode::Cmov ||
        inst.op == MOpcode::Jcc)
      needsFlags = true;
    else if (overwritesFlags(inst))
      needsFlags = false;
    --write;
    if (write != i)
      insts[write] = std::move(insts[i]);
  }
  insts.erase(insts.begin(), insts.begin() + write);
}

void removeRedundantCopies(std::vector<MInst> &insts) {
  // Compare against the surviving predecessor, so repeated reloads collapse.
  size_t kept = 0;
  for (size_t i = 0; i < insts.size(); ++i) {
    if (kept && copiesBack(insts[kept - 1], insts[i]))
      continue;
    if (kept != i)
      insts[kept] = std::move(insts[i]);
    ++kept;
  }
  insts.resize(kept);
}

Cond inverse(Cond cond) {
  switch (cond) {
  case Cond::E:
    return Cond::NE;
  case Cond::NE:
    return Cond::E;
  case Cond::L:
    return Cond::GE;
  case Cond::LE:
    return Cond::G;
  case Cond::G:
    return Cond::LE;
  case Cond::GE:
    return Cond::L;
  }
  throw std::logic_error("invalid branch condition");
}

void simplify(MBasicBlock &block, const MBasicBlock *next) {
  auto &insts = block.insts;
  removeNoOps(insts);
  removeRedundantCopies(insts);

  if (!next || insts.empty() || insts.back().op != MOpcode::Jmp)
    return;
  const auto fallthrough = MOperand::label(next->label);
  if (insts.back().operands[0] == fallthrough) {
    insts.pop_back();
  } else if (insts.size() >= 2) {
    // Jcc next; JMP other  ->  J!cc other, falling through to next.
    auto &branch = insts[insts.size() - 2];
    if (branch.op == MOpcode::Jcc && branch.operands[0] == fallthrough) {
      branch.cond = inverse(branch.cond);
      branch.operands[0] = std::move(insts.back().operands[0]);
      insts.pop_back();
      if (block.successors.size() == 2)
        std::swap(block.successors[0], block.successors[1]);
    }
  }
}

// Duplicate a bare loop test at the latch. The initial test still guards
// zero-trip loops, and the taken back edge goes straight to the body.
void foldBackEdges(std::vector<MBasicBlock> &blocks) {
  for (size_t i = 0; i + 1 < blocks.size(); ++i) {
    auto &latch = blocks[i];
    if (latch.successors.size() != 1 || latch.successors[0] >= i ||
        latch.insts.empty() || latch.insts.back().op != MOpcode::Jmp)
      continue;
    const auto &header = blocks[latch.successors[0]];
    const auto &test = header.insts;
    if (header.successors.size() != 2 || header.successors[1] != i + 1 ||
        test.size() != 3 ||
        (test[0].op != MOpcode::Cmp && test[0].op != MOpcode::Test) ||
        test[1].op != MOpcode::Jcc || test[2].op != MOpcode::Jmp)
      continue;
    latch.insts.pop_back();
    latch.insts.insert(latch.insts.end(), test.begin(), test.end());
    latch.successors = header.successors;
  }
}

} // namespace

void Peephole::run(MModule &module) {
  for (auto &function : module.functions) {
    auto &blocks = function.blocks;
    foldBackEdges(blocks);
    for (size_t i = 0; i < blocks.size(); ++i)
      simplify(blocks[i], i + 1 < blocks.size() ? &blocks[i + 1] : nullptr);
  }
}

} // namespace sysy::backend
