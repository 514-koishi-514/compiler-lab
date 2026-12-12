#include "Module.h"

#include <ostream>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace sysy::ir {

Module::~Module() {
  // Break uses across functions and between aggregate constants before
  // destroying any definitions.
  for (auto &fn : functions_)
    fn->dropAllReferences();
  for (auto &global : globals_)
    global->dropAllReferences();
  for (auto &constant : ownedConstants_)
    constant->dropAllReferences();
}

ConstantZero *Module::getZero(Type *type) {
  auto value = std::make_unique<ConstantZero>(type);
  auto *result = value.get();
  ownedConstants_.push_back(std::move(value));
  return result;
}

ConstantArray *
Module::createConstantArray(ArrayType *type,
                            const std::vector<Constant *> &elements) {
  auto value = std::make_unique<ConstantArray>(type, elements);
  auto *result = value.get();
  ownedConstants_.push_back(std::move(value));
  return result;
}

GlobalVariable *Module::getGlobalVariable(const std::string &name) const {
  auto it = globalNames_.find(name);
  return it == globalNames_.end() ? nullptr : it->second;
}

Function *Module::getFunction(const std::string &name) const {
  auto it = functionNames_.find(name);
  return it == functionNames_.end() ? nullptr : it->second;
}

GlobalVariable *Module::addGlobalVariable(const std::string &name,
                                          Type *valueType, bool isConst,
                                          Constant *initializer) {
  if (getGlobalVariable(name))
    throw std::invalid_argument("duplicate global");
  if (!initializer)
    initializer = getZero(valueType);
  auto symbol = "g_" + std::to_string(globals_.size());
  globals_.push_back(std::make_unique<GlobalVariable>(
      context_, std::move(symbol), valueType, isConst, initializer));
  auto *global = globals_.back().get();
  globalNames_.emplace(name, global);
  return global;
}

Function *Module::addFunction(const std::string &name, FunctionType *type) {
  if (getFunction(name))
    throw std::invalid_argument("duplicate function");
  static const std::unordered_set<std::string> abiNames = {
      "main", "getint", "getch", "getarray", "putint", "putch", "putarray"};
  auto symbol =
      abiNames.count(name) ? name : "fn_" + std::to_string(functions_.size());
  functions_.push_back(std::make_unique<Function>(type, std::move(symbol)));
  auto *function = functions_.back().get();
  functionNames_.emplace(name, function);
  return function;
}

void Module::print(std::ostream &os) const {
  for (const auto &global : globals_)
    global->print(os);
  for (const auto &fn : functions_) {
    os << "\n";
    fn->print(os);
  }
}

} // namespace sysy::ir
