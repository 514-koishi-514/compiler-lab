#pragma once

#include "Value.h"

#include <optional>
#include <utility>

namespace sysy::ir {

class BasicBlock;

enum class OpCode {
  Alloca,
  Load,
  Store,
  Add,
  Sub,
  Mul,
  SDiv,
  SRem,
  ICmp,
  ZExt,
  GetElementPtr,
  Br,
  Call,
  Ret,
  Phi
};

enum class ICmpPred { EQ, NE, SLT, SLE, SGT, SGE };

// An instruction becomes part of the CFG when a block takes ownership.
class Instruction : public User {
public:
  OpCode getOpCode() const { return op_; }
  BasicBlock *getParent() const { return parent_; }
  virtual void print(std::ostream &os) const = 0;
  bool isTerminator() const { return op_ == OpCode::Br || op_ == OpCode::Ret; }
  void eraseFromParent();

protected:
  Instruction(OpCode op, Type *type, std::string name = "")
      : User(type, std::move(name)), op_(op) {}

private:
  friend class BasicBlock;
  OpCode op_;
  BasicBlock *parent_ = nullptr;
};

class AllocaInst final : public Instruction {
public:
  AllocaInst(IRContext &ctx, Type *type, std::string name);
  Type *getAllocatedType() const {
    return static_cast<PointerType *>(getType())->getPointeeType();
  }
  void print(std::ostream &os) const override;
};

class LoadInst final : public Instruction {
public:
  LoadInst(Value *ptr, std::string name);
  void print(std::ostream &os) const override;
};

class StoreInst final : public Instruction {
public:
  StoreInst(IRContext &ctx, Value *value, Value *ptr);
  void print(std::ostream &os) const override;
};

class BinaryInst final : public Instruction {
public:
  BinaryInst(OpCode op, Value *lhs, Value *rhs, std::string name);
  void print(std::ostream &os) const override;
};

class ICmpInst final : public Instruction {
public:
  ICmpInst(IRContext &ctx, ICmpPred pred, Value *lhs, Value *rhs,
           std::string name);
  ICmpPred getPredicate() const { return pred_; }
  void print(std::ostream &os) const override;

private:
  ICmpPred pred_;
};

class ZExtInst final : public Instruction {
public:
  ZExtInst(IRContext &ctx, Value *value, std::string name);
  void print(std::ostream &os) const override;
};

class GetElementPtrInst final : public Instruction {
public:
  GetElementPtrInst(IRContext &ctx, Value *base,
                    const std::vector<Value *> &indices, std::string name);
  Type *getSourceElementType() const;
  void print(std::ostream &os) const override;
};

// Store CFG targets separately from the condition's def-use link.
class BranchInst final : public Instruction {
public:
  BranchInst(IRContext &ctx, BasicBlock *target);
  BranchInst(IRContext &ctx, Value *cond, BasicBlock *trueTarget,
             BasicBlock *falseTarget);
  bool isConditional() const { return targets_.size() == 2; }
  const std::vector<BasicBlock *> &getSuccessors() const { return targets_; }
  void takeSuccessor(size_t index);
  void replaceSuccessor(BasicBlock *oldBB, BasicBlock *newBB);
  void print(std::ostream &os) const override;

private:
  std::vector<BasicBlock *> targets_;
};

class CallInst final : public Instruction {
public:
  CallInst(Function *callee, const std::vector<Value *> &args,
           std::string name);
  // Arguments come first. The callee is the final operand.
  size_t getNumArgs() const { return getNumOperands() - 1; }
  Function *getCallee() const;
  void print(std::ostream &os) const override;
};

class ReturnInst final : public Instruction {
public:
  ReturnInst(IRContext &ctx, Value *value = nullptr);
  void print(std::ostream &os) const override;
};

// Blocks and operands are parallel lists with one entry per incoming edge.
class PhiInst final : public Instruction {
public:
  PhiInst(Type *type, std::string name);
  void addIncoming(Value *value, BasicBlock *block);
  void removeIncoming(size_t index);
  void removeIncomingBlock(BasicBlock *block);
  std::optional<size_t> findIncomingIndex(const BasicBlock *block) const;
  size_t getNumIncoming() const { return blocks_.size(); }
  Value *getIncomingValue(size_t i) const { return getOperand(i); }
  BasicBlock *getIncomingBlock(size_t i) const { return blocks_.at(i); }
  void print(std::ostream &os) const override;

private:
  std::vector<BasicBlock *> blocks_;
};

} // namespace sysy::ir
