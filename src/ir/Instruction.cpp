#include "Instruction.h"
#include "BasicBlock.h"
#include "Function.h"

#include <algorithm>
#include <ostream>
#include <stdexcept>

namespace sysy::ir {
namespace {

Type *pointee(Value *ptr) {
  if (!ptr || !ptr->getType()->isPointer())
    throw std::invalid_argument("expected pointer operand");
  return static_cast<PointerType *>(ptr->getType())->getPointeeType();
}

Type *integerPair(Value *lhs, Value *rhs) {
  if (!lhs || !rhs || !lhs->getType()->isInt32() ||
      lhs->getType() != rhs->getType())
    throw std::invalid_argument("expected two i32 operands");
  return lhs->getType();
}

const char *binaryName(OpCode op) {
  switch (op) {
  case OpCode::Add:
    return "add";
  case OpCode::Sub:
    return "sub";
  case OpCode::Mul:
    return "mul";
  case OpCode::SDiv:
    return "sdiv";
  case OpCode::SRem:
    return "srem";
  default:
    throw std::invalid_argument("invalid binary opcode");
  }
}

const char *predName(ICmpPred pred) {
  switch (pred) {
  case ICmpPred::EQ:
    return "eq";
  case ICmpPred::NE:
    return "ne";
  case ICmpPred::SLT:
    return "slt";
  case ICmpPred::SLE:
    return "sle";
  case ICmpPred::SGT:
    return "sgt";
  case ICmpPred::SGE:
    return "sge";
  }
  throw std::invalid_argument("invalid predicate");
}

PointerType *gepType(IRContext &ctx, Value *base,
                     const std::vector<Value *> &indices) {
  Type *element = pointee(base);
  if (element->isFunction())
    throw std::invalid_argument("cannot index a function");
  for (size_t i = 0; i < indices.size(); ++i) {
    if (!indices[i] || !indices[i]->getType()->isInt32())
      throw std::invalid_argument("GEP index must be i32");
    // The first index steps between objects of the source type.
    if (i) {
      if (!element->isArray())
        throw std::invalid_argument("too many GEP indices");
      element = static_cast<ArrayType *>(element)->getElementType();
    }
  }
  return ctx.getPointerType(element);
}

Type *callType(Function *callee) {
  if (!callee)
    throw std::invalid_argument("missing callee");
  return callee->getFunctionType()->getReturnType();
}

} // namespace

void Instruction::eraseFromParent() {
  if (!parent_)
    throw std::logic_error("instruction has no parent");
  parent_->eraseInst(this);
}

AllocaInst::AllocaInst(IRContext &ctx, Type *type, std::string name)
    : Instruction(OpCode::Alloca, ctx.getPointerType(type), std::move(name)) {
  if (type->isFunction())
    throw std::invalid_argument("cannot allocate a function");
}

void AllocaInst::print(std::ostream &os) const {
  os << getOperandName() << " = alloca " << *getAllocatedType() << ", align 4";
}

LoadInst::LoadInst(Value *ptr, std::string name)
    : Instruction(OpCode::Load, pointee(ptr), std::move(name)) {
  if (getType()->isFunction())
    throw std::invalid_argument("cannot load a function");
  addOperand(ptr);
}

void LoadInst::print(std::ostream &os) const {
  os << getOperandName() << " = load " << *getType() << ", " << *getOperand(0)
     << ", align 4";
}

StoreInst::StoreInst(IRContext &ctx, Value *value, Value *ptr)
    : Instruction(OpCode::Store, ctx.getVoidType()) {
  if (!value || value->getType() != pointee(ptr) ||
      value->getType()->isFunction())
    throw std::invalid_argument("store type mismatch");
  addOperand(value);
  addOperand(ptr);
}

void StoreInst::print(std::ostream &os) const {
  os << "store " << *getOperand(0) << ", " << *getOperand(1) << ", align 4";
}

BinaryInst::BinaryInst(OpCode op, Value *lhs, Value *rhs, std::string name)
    : Instruction(op, integerPair(lhs, rhs), std::move(name)) {
  binaryName(op);
  addOperand(lhs);
  addOperand(rhs);
}

void BinaryInst::print(std::ostream &os) const {
  os << getOperandName() << " = " << binaryName(getOpCode()) << " "
     << *getOperand(0) << ", " << getOperand(1)->getOperandName();
}

ICmpInst::ICmpInst(IRContext &ctx, ICmpPred pred, Value *lhs, Value *rhs,
                   std::string name)
    : Instruction(OpCode::ICmp, ctx.getInt1Type(), std::move(name)),
      pred_(pred) {
  integerPair(lhs, rhs);
  predName(pred);
  addOperand(lhs);
  addOperand(rhs);
}

void ICmpInst::print(std::ostream &os) const {
  os << getOperandName() << " = icmp " << predName(pred_) << " "
     << *getOperand(0) << ", " << getOperand(1)->getOperandName();
}

ZExtInst::ZExtInst(IRContext &ctx, Value *value, std::string name)
    : Instruction(OpCode::ZExt, ctx.getInt32Type(), std::move(name)) {
  if (!value || !value->getType()->isInt1())
    throw std::invalid_argument("zext requires i1");
  addOperand(value);
}

void ZExtInst::print(std::ostream &os) const {
  os << getOperandName() << " = zext " << *getOperand(0) << " to i32";
}

GetElementPtrInst::GetElementPtrInst(IRContext &ctx, Value *base,
                                     const std::vector<Value *> &indices,
                                     std::string name)
    : Instruction(OpCode::GetElementPtr, gepType(ctx, base, indices),
                  std::move(name)) {
  addOperand(base);
  for (auto *idx : indices)
    addOperand(idx);
}

Type *GetElementPtrInst::getSourceElementType() const {
  return pointee(getOperand(0));
}

void GetElementPtrInst::print(std::ostream &os) const {
  os << getOperandName() << " = getelementptr inbounds "
     << *getSourceElementType();
  for (auto *v : getOperands())
    os << ", " << *v;
}

BranchInst::BranchInst(IRContext &ctx, BasicBlock *target)
    : Instruction(OpCode::Br, ctx.getVoidType()), targets_{target} {
  if (!target)
    throw std::invalid_argument("null branch target");
}

BranchInst::BranchInst(IRContext &ctx, Value *cond, BasicBlock *trueTarget,
                       BasicBlock *falseTarget)
    : Instruction(OpCode::Br, ctx.getVoidType()),
      targets_{trueTarget, falseTarget} {
  if (!cond || !cond->getType()->isInt1() || !trueTarget || !falseTarget)
    throw std::invalid_argument("invalid conditional branch");
  addOperand(cond);
}

// Discard one CFG edge and its matching phi operands, even for parallel edges.
void BranchInst::takeSuccessor(size_t index) {
  if (!isConditional() || index > 1 || !getParent())
    throw std::logic_error("expected attached conditional branch");
  auto *dropped = targets_[1 - index];
  for (auto &inst : dropped->getInstructions()) {
    auto *phi = dynamic_cast<PhiInst *>(inst.get());
    if (!phi)
      break;
    if (auto incoming = phi->findIncomingIndex(getParent()))
      phi->removeIncoming(*incoming);
  }
  auto *taken = targets_[index];
  targets_.assign(1, taken);
  dropAllReferences();
}

void BranchInst::replaceSuccessor(BasicBlock *oldBB, BasicBlock *newBB) {
  if (!newBB || (getParent() && newBB->getParent() != getParent()->getParent()))
    throw std::invalid_argument("invalid successor");
  std::replace(targets_.begin(), targets_.end(), oldBB, newBB);
}

void BranchInst::print(std::ostream &os) const {
  os << "br ";
  if (isConditional())
    os << *getOperand(0) << ", ";
  os << "label %" << targets_[0]->getName();
  if (isConditional())
    os << ", label %" << targets_[1]->getName();
}

CallInst::CallInst(Function *callee, const std::vector<Value *> &args,
                   std::string name)
    : Instruction(OpCode::Call, callType(callee), std::move(name)) {
  const auto &params = callee->getFunctionType()->getParamTypes();
  if (params.size() != args.size())
    throw std::invalid_argument("call arity mismatch");
  for (size_t i = 0; i < args.size(); ++i) {
    if (!args[i] || params[i] != args[i]->getType())
      throw std::invalid_argument("call argument type mismatch");
    addOperand(args[i]);
  }
  addOperand(callee);
}

Function *CallInst::getCallee() const {
  return static_cast<Function *>(getOperand(getNumArgs()));
}

void CallInst::print(std::ostream &os) const {
  if (!getType()->isVoid())
    os << getOperandName() << " = ";
  os << "call " << *getType() << " " << getCallee()->getOperandName() << "(";
  for (size_t i = 0; i < getNumArgs(); ++i) {
    if (i)
      os << ", ";
    os << *getOperand(i);
  }
  os << ")";
}

ReturnInst::ReturnInst(IRContext &ctx, Value *value)
    : Instruction(OpCode::Ret, ctx.getVoidType()) {
  if (value)
    addOperand(value);
}

void ReturnInst::print(std::ostream &os) const {
  os << "ret ";
  if (getNumOperands())
    os << *getOperand(0);
  else
    os << "void";
}

PhiInst::PhiInst(Type *type, std::string name)
    : Instruction(OpCode::Phi, type, std::move(name)) {
  if (type->isVoid() || type->isFunction())
    throw std::invalid_argument("invalid phi type");
}

void PhiInst::addIncoming(Value *value, BasicBlock *block) {
  if (!value || value->getType() != getType() || !block ||
      (getParent() && block->getParent() != getParent()->getParent()))
    throw std::invalid_argument("invalid phi incoming edge");
  blocks_.push_back(block);
  try {
    addOperand(value);
  } catch (...) {
    blocks_.pop_back();
    throw;
  }
}

void PhiInst::removeIncoming(size_t index) {
  eraseOperand(index);
  blocks_.erase(blocks_.begin() + index);
}

void PhiInst::removeIncomingBlock(BasicBlock *block) {
  for (size_t i = blocks_.size(); i > 0; --i) {
    if (blocks_[i - 1] == block)
      removeIncoming(i - 1);
  }
}

std::optional<size_t>
PhiInst::findIncomingIndex(const BasicBlock *block) const {
  auto it = std::find(blocks_.begin(), blocks_.end(), block);
  if (it == blocks_.end())
    return std::nullopt;
  return static_cast<size_t>(it - blocks_.begin());
}

void PhiInst::print(std::ostream &os) const {
  os << getOperandName() << " = phi " << *getType() << " ";
  for (size_t i = 0; i < getNumIncoming(); ++i) {
    if (i)
      os << ", ";
    os << "[ " << getIncomingValue(i)->getOperandName() << ", %"
       << getIncomingBlock(i)->getName() << " ]";
  }
}

} // namespace sysy::ir
