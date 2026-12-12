#pragma once

#include "Function.h"

#include <memory>
#include <utility>

namespace sysy::ir {

// Emit into the current block. Hoist allocas to the function entry so loops
// reuse storage and the backend can assign fixed frame offsets.
class IRBuilder {
public:
  explicit IRBuilder(IRContext &ctx) : ctx_(ctx) {}
  void setInsertPoint(BasicBlock *block) { insertBlock_ = block; }
  BasicBlock *getInsertBlock() const { return insertBlock_; }

  AllocaInst *createEntryAlloca(Function *function, Type *type);
  AllocaInst *createAlloca(Type *type);
  LoadInst *createLoad(Value *ptr);
  StoreInst *createStore(Value *value, Value *ptr);

  BinaryInst *createBinary(OpCode op, Value *lhs, Value *rhs);
  BinaryInst *createAdd(Value *lhs, Value *rhs) {
    return createBinary(OpCode::Add, lhs, rhs);
  }
  BinaryInst *createSub(Value *lhs, Value *rhs) {
    return createBinary(OpCode::Sub, lhs, rhs);
  }
  BinaryInst *createMul(Value *lhs, Value *rhs) {
    return createBinary(OpCode::Mul, lhs, rhs);
  }
  BinaryInst *createSDiv(Value *lhs, Value *rhs) {
    return createBinary(OpCode::SDiv, lhs, rhs);
  }
  BinaryInst *createSRem(Value *lhs, Value *rhs) {
    return createBinary(OpCode::SRem, lhs, rhs);
  }
  ICmpInst *createICmp(ICmpPred pred, Value *lhs, Value *rhs);
  ZExtInst *createZExt(Value *value);
  GetElementPtrInst *createGEP(Value *base,
                               const std::vector<Value *> &indices);

  BranchInst *createBr(BasicBlock *target);
  BranchInst *createCondBr(Value *cond, BasicBlock *trueTarget,
                           BasicBlock *falseTarget);
  CallInst *createCall(Function *callee, const std::vector<Value *> &args = {});
  ReturnInst *createRet(Value *value);
  ReturnInst *createRetVoid();
  PhiInst *createPhi(Type *type);

private:
  BasicBlock &block() const;
  std::string nextName() const;

  template <class T, class... Args>
  T *append(Args &&...args) {
    return static_cast<T *>(
        block().appendInst(std::make_unique<T>(std::forward<Args>(args)...)));
  }

  IRContext &ctx_;
  BasicBlock *insertBlock_ = nullptr;
};

} // namespace sysy::ir
