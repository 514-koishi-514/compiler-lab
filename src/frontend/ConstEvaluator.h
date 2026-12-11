#pragma once

#include "SymbolTable.h"
#include "SysYParser.h"
#include <optional>

namespace sysy::frontend {

class ConstEvaluator {
public:
  explicit ConstEvaluator(const SymbolTable &symbols) : symbols_(symbols) {}
  int32_t evaluate(SysYParser::ConstExpContext *expr) const;
  int32_t evaluate(SysYParser::ExpContext *expr) const;
  std::optional<int32_t> tryEvaluate(SysYParser::ExpContext *expr) const;
  static int32_t literal(SysYParser::NumberContext *number);

private:
  std::optional<int32_t> eval(SysYParser::AddExpContext *expr) const;
  std::optional<int32_t> eval(SysYParser::MulExpContext *expr) const;
  std::optional<int32_t> eval(SysYParser::UnaryExpContext *expr) const;
  const SymbolTable &symbols_;
};

} // namespace sysy::frontend
