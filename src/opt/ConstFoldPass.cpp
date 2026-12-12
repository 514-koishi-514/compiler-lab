#include "ConstFoldPass.h"
#include "ir/Module.h"

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <unordered_set>
#include <utility>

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
    if (rightOne || (right && right->getValue() == -1))
      return zero;
    break;
  default:
    break;
  }
  return nullptr;
}

// A comparison of a zero-extended i1 against zero tests the i1 directly.
Value *extendedCondition(const ICmpInst &inst) {
  auto *lhs = inst.getOperand(0);
  auto *rhs = inst.getOperand(1);
  if (dynamic_cast<ConstantInt *>(lhs))
    std::swap(lhs, rhs);
  auto *zero = dynamic_cast<ConstantInt *>(rhs);
  auto *ext = dynamic_cast<ZExtInst *>(lhs);
  return ext && zero && zero->isZero() ? ext->getOperand(0) : nullptr;
}

ICmpPred inverse(ICmpPred pred) {
  switch (pred) {
  case ICmpPred::EQ:
    return ICmpPred::NE;
  case ICmpPred::NE:
    return ICmpPred::EQ;
  case ICmpPred::SLT:
    return ICmpPred::SGE;
  case ICmpPred::SLE:
    return ICmpPred::SGT;
  case ICmpPred::SGT:
    return ICmpPred::SLE;
  case ICmpPred::SGE:
    return ICmpPred::SLT;
  }
  throw std::logic_error("invalid comparison predicate");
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
      return inst.getPredicate() == ICmpPred::NE ? extendedCondition(inst)
                                                 : nullptr;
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

// Split x + c, c + x or x - c into a base and an offset modulo 2^32.
Value *splitOffset(const Instruction &inst, uint32_t &offset) {
  const auto op = inst.getOpCode();
  if (op != OpCode::Add && op != OpCode::Sub)
    return nullptr;
  auto *lhs = inst.getOperand(0);
  auto *rhs = inst.getOperand(1);
  if (op == OpCode::Add && dynamic_cast<ConstantInt *>(lhs))
    std::swap(lhs, rhs);
  auto *constant = dynamic_cast<ConstantInt *>(rhs);
  if (!constant)
    return nullptr;
  const uint32_t value = constant->getValue();
  offset += op == OpCode::Add ? value : 0u - value;
  return lhs;
}

std::unique_ptr<Instruction> rewrite(const Instruction &inst, IRContext &ctx) {
  if (auto *cmp = dynamic_cast<const ICmpInst *>(&inst)) {
    if (cmp->getPredicate() == ICmpPred::EQ) {
      auto *cond = dynamic_cast<ICmpInst *>(extendedCondition(*cmp));
      if (cond)
        return std::make_unique<ICmpInst>(ctx, inverse(cond->getPredicate()),
                                          cond->getOperand(0),
                                          cond->getOperand(1), inst.getName());
    }
  }

  if (inst.getOpCode() == OpCode::Mul) {
    for (size_t i = 0; i < 2; ++i) {
      auto *factor = dynamic_cast<ConstantInt *>(inst.getOperand(i));
      if (factor && factor->getValue() == -1)
        return std::make_unique<BinaryInst>(OpCode::Sub, ctx.getInt32(0),
                                            inst.getOperand(1 - i),
                                            inst.getName());
    }
  }

  uint32_t offset = 0;
  if (auto *inner = dynamic_cast<Instruction *>(splitOffset(inst, offset))) {
    if (auto *base = splitOffset(*inner, offset))
      return std::make_unique<BinaryInst>(
          OpCode::Add, base, ctx.getInt32(signedI32(offset)), inst.getName());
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
  bool changed = false;
  std::unordered_set<Instruction *> folded;
  const auto &instructions = block.getInstructions();
  for (size_t i = 0; i < instructions.size(); ++i) {
    auto &inst = instructions[i];
    if (auto *br = dynamic_cast<BranchInst *>(inst.get())) {
      changed |= foldBranch(*br);
    } else if (auto *value = foldValue(*inst, ctx)) {
      inst->replaceAllUsesWith(value);
      folded.insert(inst.get());
    } else if (auto next = rewrite(*inst, ctx)) {
      block.replaceInst(i, std::move(next));
      changed = true;
    }
  }
  block.eraseInsts(folded);
  return changed || !folded.empty();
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
