#include "IRBuilder.h"

#include <stdexcept>

namespace sysy::ir {

BasicBlock &IRBuilder::block() const {
  if (!insertBlock_)
    throw std::logic_error("builder has no insertion point");
  return *insertBlock_;
}

std::string IRBuilder::nextName() const {
  return block().getParent()->nextValueName();
}

AllocaInst *IRBuilder::createEntryAlloca(Function *function, Type *type) {
  if (!function || !function->getEntryBlock())
    throw std::logic_error("alloca requires an entry block");
  auto alloc =
      std::make_unique<AllocaInst>(ctx_, type, function->nextValueName());
  return static_cast<AllocaInst *>(
      function->getEntryBlock()->insertFront(std::move(alloc)));
}

AllocaInst *IRBuilder::createAlloca(Type *type) {
  return createEntryAlloca(block().getParent(), type);
}

LoadInst *IRBuilder::createLoad(Value *ptr) {
  return append<LoadInst>(ptr, nextName());
}

StoreInst *IRBuilder::createStore(Value *value, Value *ptr) {
  return append<StoreInst>(ctx_, value, ptr);
}

BinaryInst *IRBuilder::createBinary(OpCode op, Value *lhs, Value *rhs) {
  return append<BinaryInst>(op, lhs, rhs, nextName());
}

ICmpInst *IRBuilder::createICmp(ICmpPred pred, Value *lhs, Value *rhs) {
  return append<ICmpInst>(ctx_, pred, lhs, rhs, nextName());
}

ZExtInst *IRBuilder::createZExt(Value *value) {
  return append<ZExtInst>(ctx_, value, nextName());
}

GetElementPtrInst *IRBuilder::createGEP(Value *base,
                                        const std::vector<Value *> &indices) {
  return append<GetElementPtrInst>(ctx_, base, indices, nextName());
}

BranchInst *IRBuilder::createBr(BasicBlock *target) {
  return append<BranchInst>(ctx_, target);
}

BranchInst *IRBuilder::createCondBr(Value *cond, BasicBlock *trueTarget,
                                    BasicBlock *falseTarget) {
  return append<BranchInst>(ctx_, cond, trueTarget, falseTarget);
}

CallInst *IRBuilder::createCall(Function *callee,
                                const std::vector<Value *> &args) {
  if (!callee)
    throw std::invalid_argument("missing callee");
  const auto *result = callee->getFunctionType()->getReturnType();
  return append<CallInst>(callee, args, result->isVoid() ? "" : nextName());
}

ReturnInst *IRBuilder::createRet(Value *value) {
  if (!value || value->getType()->isVoid())
    throw std::invalid_argument("missing return value");
  return append<ReturnInst>(ctx_, value);
}

ReturnInst *IRBuilder::createRetVoid() {
  return append<ReturnInst>(ctx_);
}

PhiInst *IRBuilder::createPhi(Type *type) {
  return static_cast<PhiInst *>(
      block().insertFront(std::make_unique<PhiInst>(type, nextName())));
}

} // namespace sysy::ir
