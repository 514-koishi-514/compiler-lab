#include "ConstFoldPass.h"
#include "ir/Module.h"

#include <cstdint>
#include <vector>

namespace sysy::opt {
using namespace ir;

namespace {

Value *evaluateBinary(OpCode op, int32_t lhs, int32_t rhs, IRContext &ctx) {
  // Unsigned arithmetic gives the wraparound semantics of plain LLVM i32.
  const uint32_t left = lhs;
  const uint32_t right = rhs;
  switch (op) {
  case OpCode::Add:
    return ctx.getInt32(signedI32(left + right));
  case OpCode::Sub:
    return ctx.getInt32(signedI32(left - right));
  case OpCode::Mul:
    return ctx.getInt32(signedI32(left * right));
  case OpCode::SDiv:
  case OpCode::SRem:
    if (!rhs || (lhs == INT32_MIN && rhs == -1))
      return nullptr;
    return ctx.getInt32(op == OpCode::SDiv ? lhs / rhs : lhs % rhs);
  default:
    return nullptr;
  }
}

Value *foldBinary(const BinaryInst &inst, IRContext &ctx) {
  auto *lhs = inst.getOperand(0);
  auto *rhs = inst.getOperand(1);
  auto *left = dynamic_cast<ConstantInt *>(lhs);
  auto *right = dynamic_cast<ConstantInt *>(rhs);
  const auto op = inst.getOpCode();
  if (left && right)
    return evaluateBinary(op, left->getValue(), right->getValue(), ctx);

  auto *zero = ctx.getInt32(0);
  const bool leftZero = left && left->isZero();
  const bool rightZero = right && right->isZero();
  const bool rightOne = right && right->getValue() == 1;
  switch (op) {
  case OpCode::Add:
    if (leftZero)
      return rhs;
    if (rightZero)
      return lhs;
    break;
  case OpCode::Sub:
    if (lhs == rhs)
      return zero;
    if (rightZero)
      return lhs;
    break;
  case OpCode::Mul:
    if (leftZero || rightZero)
      return zero;
    if (left && left->getValue() == 1)
      return rhs;
    if (rightOne)
      return lhs;
    break;
  case OpCode::SDiv:
    if (rightOne)
      return lhs;
    break;
  case OpCode::SRem:
    if (rightOne)
      return zero;
    break;
  default:
    break;
  }
  return nullptr;
}

Value *foldCompare(const ICmpInst &inst, IRContext &ctx) {
  auto *lhs = inst.getOperand(0);
  auto *rhs = inst.getOperand(1);
  // For x compared with itself, every predicate has the same result as 0 vs 0.
  int32_t a = 0, b = 0;
  if (lhs != rhs) {
    auto *left = dynamic_cast<ConstantInt *>(lhs);
    auto *right = dynamic_cast<ConstantInt *>(rhs);
    if (!left || !right)
      return nullptr;
    a = left->getValue();
    b = right->getValue();
  }
  switch (inst.getPredicate()) {
  case ICmpPred::EQ:
    return ctx.getInt1(a == b);
  case ICmpPred::NE:
    return ctx.getInt1(a != b);
  case ICmpPred::SLT:
    return ctx.getInt1(a < b);
  case ICmpPred::SLE:
    return ctx.getInt1(a <= b);
  case ICmpPred::SGT:
    return ctx.getInt1(a > b);
  case ICmpPred::SGE:
    return ctx.getInt1(a >= b);
  }
  return nullptr;
}

Value *foldPhi(const Instruction &phi) {
  // A loop backedge carrying the phi itself introduces no new value.
  Value *common = nullptr;
  for (auto *value : phi.getOperands()) {
    if (value == &phi)
      continue;
    if (common && value != common)
      return nullptr;
    common = value;
  }
  return common;
}

Value *foldValue(const Instruction &inst, IRContext &ctx) {
  if (auto *binary = dynamic_cast<const BinaryInst *>(&inst))
    return foldBinary(*binary, ctx);
  if (auto *cmp = dynamic_cast<const ICmpInst *>(&inst))
    return foldCompare(*cmp, ctx);
  if (inst.getOpCode() == OpCode::Phi)
    return foldPhi(inst);
  if (inst.getOpCode() == OpCode::ZExt) {
    if (auto *value = dynamic_cast<ConstantInt *>(inst.getOperand(0)))
      return ctx.getInt32(!value->isZero());
  }
  return nullptr;
}

bool foldBranch(BranchInst &br) {
  if (!br.isConditional())
    return false;
  if (br.getSuccessors()[0] == br.getSuccessors()[1]) {
    br.takeSuccessor(0);
  } else if (auto *cond = dynamic_cast<ConstantInt *>(br.getOperand(0))) {
    br.takeSuccessor(cond->isZero() ? 1 : 0);
  } else {
    return false;
  }
  return true;
}

bool foldBlock(BasicBlock &block, IRContext &ctx) {
  bool branchChanged = false;
  std::vector<Instruction *> folded;
  for (auto &inst : block.getInstructions()) {
    if (auto *br = dynamic_cast<BranchInst *>(inst.get())) {
      branchChanged = foldBranch(*br);
    } else if (auto *value = foldValue(*inst, ctx)) {
      inst->replaceAllUsesWith(value);
      folded.push_back(inst.get());
    }
  }
  for (auto *inst : folded)
    inst->eraseFromParent();
  return branchChanged || !folded.empty();
}

} // namespace

bool ConstFoldPass::run(Module &module) {
  bool changed = false;
  for (auto &function : module.getFunctions()) {
    for (auto &block : function->getBlocks())
      changed |= foldBlock(*block, module.getContext());
  }
  return changed;
}

} // namespace sysy::opt
