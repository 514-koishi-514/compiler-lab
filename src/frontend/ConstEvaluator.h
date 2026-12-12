#pragma once

#include "SysYParser.h"

#include <cstdint>
#include <optional>

namespace sysy::frontend {

class SymbolTable;

// Evaluate required constants for declarations. Local initializers can use
// tryEvaluate to leave runtime expressions for the IR builder.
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
  std::optional<int32_t> eval(SysYParser::LValContext *lval) const;

  const SymbolTable &symbols_;
};

} // namespace sysy::frontend
