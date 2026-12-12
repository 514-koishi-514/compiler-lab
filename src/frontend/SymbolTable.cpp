#include "SymbolTable.h"

#include <stdexcept>
#include <utility>

namespace sysy::frontend {

void SymbolTable::enterScope() {
  scopes_.emplace_back();
}

void SymbolTable::exitScope() {
  if (isGlobalScope())
    throw std::logic_error("cannot leave global scope");
  scopes_.pop_back();
}

VarSymbol &SymbolTable::defineVar(const std::string &name, VarSymbol symbol) {
  auto [it, inserted] = scopes_.back().emplace(name, std::move(symbol));
  if (!inserted)
    throw std::invalid_argument("duplicate variable: " + name);
  return it->second;
}

const VarSymbol &SymbolTable::lookupVar(const std::string &name) const {
  for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
    auto found = it->find(name);
    if (found != it->end())
      return found->second;
  }
  throw std::invalid_argument("unknown variable: " + name);
}

void SymbolTable::defineFunc(const std::string &name, FuncSymbol symbol) {
  if (!functions_.emplace(name, std::move(symbol)).second)
    throw std::invalid_argument("duplicate function: " + name);
}

const FuncSymbol &SymbolTable::lookupFunc(const std::string &name) const {
  auto it = functions_.find(name);
  if (it == functions_.end())
    throw std::invalid_argument("unknown function: " + name);
  return it->second;
}

} // namespace sysy::frontend
