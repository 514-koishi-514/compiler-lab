#pragma once

#include "ir/Function.h"

namespace sysy::frontend {

struct VarSymbol {
  ir::Value *addr = nullptr;
  ir::Type *valueType = nullptr;
  bool isConst = false;
  bool isParamArray = false;
  std::vector<size_t> dims;
  int32_t constVal = 0;
  std::vector<int32_t> constArrayValues;
};

struct FuncSymbol {
  ir::Function *func;
  bool isVoid;
  std::vector<std::vector<size_t>> paramDims;
};

class SymbolTable {
public:
  void enterScope();
  void exitScope();
  bool isGlobalScope() const { return scopes_.size() == 1; }
  VarSymbol &defineVar(const std::string &name, VarSymbol symbol);
  const VarSymbol &lookupVar(const std::string &name) const;
  void defineFunc(const std::string &name, FuncSymbol symbol);
  const FuncSymbol &lookupFunc(const std::string &name) const;

private:
  std::vector<std::unordered_map<std::string, VarSymbol>> scopes_{1};
  std::unordered_map<std::string, FuncSymbol> functions_;
};

} // namespace sysy::frontend
