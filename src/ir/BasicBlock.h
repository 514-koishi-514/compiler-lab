#pragma once

#include "Instruction.h"

#include <memory>
#include <unordered_set>

namespace sysy::ir {

// Own the instruction sequence. Phis come first and the single terminator
// of a completed block determines its outgoing edges.
class BasicBlock {
public:
  BasicBlock(std::string name, Function *parent);
  ~BasicBlock();
  BasicBlock(const BasicBlock &) = delete;
  BasicBlock &operator=(const BasicBlock &) = delete;

  const std::string &getName() const { return name_; }
  Function *getParent() const { return parent_; }
  const std::vector<std::unique_ptr<Instruction>> &getInstructions() const {
    return instructions_;
  }

  Instruction *appendInst(std::unique_ptr<Instruction> inst);
  Instruction *insertFront(std::unique_ptr<Instruction> inst);
  Instruction *insertBeforeTerminator(std::unique_ptr<Instruction> inst);
  void replaceInst(size_t index, std::unique_ptr<Instruction> replacement);
  void moveBeforeTerminator(BasicBlock &source, size_t index);
  void eraseInst(Instruction *inst);
  void eraseInsts(const std::unordered_set<Instruction *> &dead);

  bool isTerminated() const { return getTerminator() != nullptr; }
  Instruction *getTerminator() const;
  std::vector<BasicBlock *> getPredecessors() const;
  std::vector<BasicBlock *> getSuccessors() const;
  void dropAllReferences();
  void print(std::ostream &os) const;

private:
  void validateInsertion(size_t pos, const Instruction &inst) const;
  Instruction *insert(size_t pos, std::unique_ptr<Instruction> inst);

  std::string name_;
  Function *parent_;
  std::vector<std::unique_ptr<Instruction>> instructions_;
};

} // namespace sysy::ir
