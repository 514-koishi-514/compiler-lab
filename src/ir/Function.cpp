#include "Function.h"
#include <algorithm>
#include <ostream>
#include <stdexcept>

namespace sysy::ir {

Function::Function(FunctionType *type, std::string name)
    : Value(type, std::move(name)) {
  for (auto *param : type->getParamTypes())
    args_.push_back(std::make_unique<Argument>(param, this, args_.size()));
}

Function::~Function() {
  dropAllReferences();
}

void Function::dropAllReferences() {
  for (auto &block : blocks_)
    block->dropAllReferences();
}

std::string Function::getOperandName() const {
  return "@" + getName();
}

std::string Function::nextValueName(const std::string &prefix) {
  return prefix + std::to_string(valueCounter_++);
}

std::string Function::nextBlockName(const std::string &prefix) {
  return prefix + "_" + std::to_string(blockCounter_++);
}

BasicBlock *Function::createBasicBlock(const std::string & /*hint*/) {
  // Keep printed labels independent of source identifiers.
  blocks_.push_back(std::make_unique<BasicBlock>(nextBlockName(), this));
  return blocks_.back().get();
}

// Callers detach incoming control-flow edges and value uses first.
void Function::eraseBasicBlock(BasicBlock *block) {
  auto it = std::find_if(blocks_.begin(), blocks_.end(),
                         [block](const auto &p) { return p.get() == block; });
  if (it == blocks_.end() || it == blocks_.begin())
    throw std::logic_error("cannot erase missing or entry block");
  blocks_.erase(it);
}

void Function::print(std::ostream &os) const {
  os << (isDeclaration() ? "declare " : "define ")
     << *getFunctionType()->getReturnType() << " " << getOperandName() << "(";
  for (size_t i = 0; i < args_.size(); ++i) {
    if (i)
      os << ", ";
    if (isDeclaration())
      os << *args_[i]->getType();
    else
      os << *args_[i];
  }
  os << ")";
  if (isDeclaration()) {
    os << "\n";
    return;
  }
  os << " {\n";
  for (auto &block : blocks_)
    block->print(os);
  os << "}\n";
}

} // namespace sysy::ir
