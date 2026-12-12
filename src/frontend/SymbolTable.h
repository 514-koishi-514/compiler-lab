#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace sysy::ir {
class Function;
class Type;
class Value;
} // namespace sysy::ir

namespace sysy::frontend {

// The address names IR storage. Const objects also keep their row-major
// contents for expressions used in later declarations.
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
  // An array parameter has an unsized first dimension, represented by zero.
  std::vector<std::vector<size_t>> paramDims;
};

// Function lookup stays independent of local variables with the same name.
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
