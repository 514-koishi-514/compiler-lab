#include "BasicBlock.h"
#include "Function.h"

#include <algorithm>
#include <ostream>
#include <stdexcept>
#include <utility>

namespace sysy::ir {

BasicBlock::BasicBlock(std::string name, Function *parent)
    : name_(std::move(name)), parent_(parent) {
  if (!parent)
    throw std::invalid_argument("block requires a parent");
}

BasicBlock::~BasicBlock() {
  dropAllReferences();
}

void BasicBlock::dropAllReferences() {
  for (auto &inst : instructions_)
    inst->dropAllReferences();
}

Instruction *BasicBlock::getTerminator() const {
  if (instructions_.empty() || !instructions_.back()->isTerminator())
    return nullptr;
  return instructions_.back().get();
}

void BasicBlock::validateInsertion(size_t pos, const Instruction &inst) const {
  const bool atEnd = pos == instructions_.size();
  if ((atEnd && isTerminated()) || (inst.isTerminator() && !atEnd))
    throw std::logic_error("terminator must end block");
  const auto op = inst.getOpCode();
  if (op == OpCode::Phi && pos &&
      instructions_[pos - 1]->getOpCode() != OpCode::Phi)
    throw std::logic_error("phi must precede ordinary instructions");
  if (op != OpCode::Phi && !atEnd &&
      instructions_[pos]->getOpCode() == OpCode::Phi)
    throw std::logic_error("cannot insert before phi");
  if (op == OpCode::Alloca && this != parent_->getEntryBlock())
    throw std::logic_error("alloca belongs in entry");

  if (const auto *branch = dynamic_cast<const BranchInst *>(&inst)) {
    for (const auto *target : branch->getSuccessors()) {
      if (target->getParent() != parent_)
        throw std::invalid_argument("branch leaves function");
    }
  }
  if (op == OpCode::Ret) {
    const auto *result = parent_->getFunctionType()->getReturnType();
    const bool matches = inst.getNumOperands()
                             ? inst.getOperand(0)->getType() == result
                             : result->isVoid();
    if (!matches)
      throw std::invalid_argument("return type mismatch");
  }
}

Instruction *BasicBlock::insert(size_t pos, std::unique_ptr<Instruction> inst) {
  if (!inst)
    throw std::invalid_argument("missing instruction");
  validateInsertion(pos, *inst);
  inst->parent_ = this;
  auto it = instructions_.insert(instructions_.begin() + pos, std::move(inst));
  return it->get();
}

Instruction *BasicBlock::appendInst(std::unique_ptr<Instruction> inst) {
  return insert(instructions_.size(), std::move(inst));
}

Instruction *BasicBlock::insertFront(std::unique_ptr<Instruction> inst) {
  size_t pos = 0;
  if (inst && inst->getOpCode() != OpCode::Phi) {
    while (pos < instructions_.size() &&
           instructions_[pos]->getOpCode() == OpCode::Phi)
      ++pos;
  }
  return insert(pos, std::move(inst));
}

Instruction *
BasicBlock::insertBeforeTerminator(std::unique_ptr<Instruction> inst) {
  return insert(instructions_.size() - (isTerminated() ? 1 : 0),
                std::move(inst));
}

void BasicBlock::eraseInst(Instruction *inst) {
  auto it = std::find_if(instructions_.begin(), instructions_.end(),
                         [inst](const auto &p) { return p.get() == inst; });
  if (it == instructions_.end() || inst->hasUses())
    throw std::logic_error("cannot erase missing or used instruction");
  instructions_.erase(it);
}

std::vector<BasicBlock *> BasicBlock::getSuccessors() const {
  if (auto *br = dynamic_cast<BranchInst *>(getTerminator()))
    return br->getSuccessors();
  return {};
}

std::vector<BasicBlock *> BasicBlock::getPredecessors() const {
  std::vector<BasicBlock *> preds;
  for (const auto &block : parent_->getBlocks()) {
    for (const auto *succ : block->getSuccessors()) {
      if (succ == this)
        preds.push_back(block.get());
    }
  }
  return preds;
}

void BasicBlock::print(std::ostream &os) const {
  if (!isTerminated())
    throw std::logic_error("cannot print unterminated block");
  os << name_ << ":\n";
  for (auto &inst : instructions_) {
    os << "  ";
    inst->print(os);
    os << "\n";
  }
}

} // namespace sysy::ir
