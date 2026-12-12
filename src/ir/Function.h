#pragma once

#include "BasicBlock.h"

namespace sysy::ir {

// Own arguments and blocks in emission order. A declaration has no blocks,
// and the first block of a definition is its entry.
class Function final : public Value {
public:
  Function(FunctionType *type, std::string name);
  ~Function() override;

  FunctionType *getFunctionType() const {
    return static_cast<FunctionType *>(getType());
  }
  std::string getOperandName() const override;
  const std::vector<std::unique_ptr<Argument>> &getArgs() const {
    return args_;
  }
  Argument *getArg(size_t idx) const { return args_.at(idx).get(); }

  const std::vector<std::unique_ptr<BasicBlock>> &getBlocks() const {
    return blocks_;
  }
  bool isDeclaration() const { return blocks_.empty(); }
  BasicBlock *createBasicBlock(const std::string &hint = "");
  // Detach incoming edges and uses before removing a block.
  void eraseBasicBlock(BasicBlock *block);
  BasicBlock *getEntryBlock() const {
    return blocks_.empty() ? nullptr : blocks_.front().get();
  }

  std::string nextValueName(const std::string &prefix = "v");
  std::string nextBlockName(const std::string &prefix = "bb");
  void dropAllReferences();
  void print(std::ostream &os) const;

private:
  std::vector<std::unique_ptr<Argument>> args_;
  std::vector<std::unique_ptr<BasicBlock>> blocks_;
  size_t valueCounter_ = 0;
  size_t blockCounter_ = 0;
};

} // namespace sysy::ir
