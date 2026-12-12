#pragma once

#include "Function.h"

#include <unordered_map>

namespace sysy::ir {

// Own the IR and its context. Lookups use source names, while the LLVM 14
// printer and backend see only short symbols and the public ABI names.
class Module {
public:
  ~Module();

  IRContext &getContext() { return context_; }
  const std::vector<std::unique_ptr<GlobalVariable>> &getGlobals() const {
    return globals_;
  }
  const std::vector<std::unique_ptr<Function>> &getFunctions() const {
    return functions_;
  }

  ConstantZero *getZero(Type *type);
  ConstantArray *createConstantArray(ArrayType *type,
                                     const std::vector<Constant *> &elements);

  GlobalVariable *addGlobalVariable(const std::string &name, Type *valueType,
                                    bool isConst = false,
                                    Constant *initializer = nullptr);
  Function *addFunction(const std::string &name, FunctionType *type);
  Function *getFunction(const std::string &name) const;
  GlobalVariable *getGlobalVariable(const std::string &name) const;
  void print(std::ostream &os) const;

private:
  IRContext context_;
  std::vector<std::unique_ptr<Constant>> ownedConstants_;
  std::vector<std::unique_ptr<GlobalVariable>> globals_;
  std::vector<std::unique_ptr<Function>> functions_;
  std::unordered_map<std::string, GlobalVariable *> globalNames_;
  std::unordered_map<std::string, Function *> functionNames_;
};

} // namespace sysy::ir
