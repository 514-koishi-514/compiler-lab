#include "ConstFoldPass.h"
#include <cstdint>
#include "ir/Module.h"

namespace sysy::opt {
using namespace ir;
namespace {
// Map the unsigned low word into the signed i32 range portably in C++17.
int32_t signedWord(uint32_t word) {
  if (word <= INT32_MAX)
    return static_cast<int32_t>(word);
  return -1 - static_cast<int32_t>(UINT32_MAX - word);
}

Value *foldBinary(BinaryInst &inst, IRContext &ctx) {
  auto *lhs = inst.getOperand(0);
  auto *rhs = inst.getOperand(1);
  auto *left = dynamic_cast<ConstantInt *>(lhs);
  auto *right = dynamic_cast<ConstantInt *>(rhs);
  auto op = inst.getOpCode();
  if (left && right) {
    int32_t a = left->getValue(), b = right->getValue();
    uint32_t u = a, v = b;
    switch (op) {
    case OpCode::Add:
      return ctx.getInt32(signedWord(u + v));
    case OpCode::Sub:
      return ctx.getInt32(signedWord(u - v));
    case OpCode::Mul:
      return ctx.getInt32(signedWord(u * v));
    case OpCode::SDiv:
    case OpCode::SRem:
      if (!b || (a == INT32_MIN && b == -1))
        return nullptr;
      return ctx.getInt32(op == OpCode::SDiv ? a / b : a % b);
    default:
      return nullptr;
    }
  }
  auto *zero = ctx.getInt32(0);
  bool leftZero = left && left->isZero();
  bool rightZero = right && right->isZero();
  bool rightOne = right && right->getValue() == 1;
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

Value *foldCompare(ICmpInst &inst, IRContext &ctx) {
  auto *lhs = inst.getOperand(0);
  auto *rhs = inst.getOperand(1);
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

Value *foldValue(Instruction &inst, IRContext &ctx) {
  if (auto *binary = dynamic_cast<BinaryInst *>(&inst))
    return foldBinary(*binary, ctx);
  if (auto *cmp = dynamic_cast<ICmpInst *>(&inst))
    return foldCompare(*cmp, ctx);
  if (inst.getOpCode() == OpCode::ZExt)
    if (auto *value = dynamic_cast<ConstantInt *>(inst.getOperand(0)))
      return ctx.getInt32(!value->isZero());
  if (inst.getOpCode() == OpCode::Phi) {
    Value *common = nullptr;
    for (auto *value : inst.getOperands()) {
      if (value == &inst)
        continue;
      if (common && value != common)
        return nullptr;
      common = value;
    }
    return common;
  }
  return nullptr;
}

bool foldBranch(BranchInst &br) {
  if (!br.isConditional())
    return false;
  if (br.getSuccessors()[0] == br.getSuccessors()[1])
    br.takeSuccessor(0);
  else if (auto *cond = dynamic_cast<ConstantInt *>(br.getOperand(0)))
    br.takeSuccessor(cond->isZero() ? 1 : 0);
  else
    return false;
  return true;
}
} // namespace

bool ConstFoldPass::run(Module &module) {
  bool changed = false;
  for (auto &function : module.getFunctions())
    for (auto &block : function->getBlocks()) {
      std::vector<Instruction *> folded;
      for (auto &inst : block->getInstructions()) {
        if (auto *br = dynamic_cast<BranchInst *>(inst.get()))
          changed |= foldBranch(*br);
        else if (auto *value = foldValue(*inst, module.getContext())) {
          inst->replaceAllUsesWith(value);
          folded.push_back(inst.get());
        }
      }
      for (auto *inst : folded)
        inst->eraseFromParent();
      changed |= !folded.empty();
    }
  return changed;
}
} // namespace sysy::opt
