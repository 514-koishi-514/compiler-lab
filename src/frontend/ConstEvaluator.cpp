#include "ConstEvaluator.h"
#include "SymbolTable.h"
#include "ir/Type.h"

#include <cstddef>
#include <stdexcept>
#include <string>

namespace sysy::frontend {
namespace {

int32_t requireConstant(std::optional<int32_t> value) {
  if (!value)
    throw std::invalid_argument("expected a constant integer expression");
  return *value;
}

} // namespace

int32_t ConstEvaluator::literal(SysYParser::NumberContext *number) {
  // Parse the magnitude before unary minus, including 2147483648 in INT_MIN.
  const auto magnitude = std::stoull(number->getText(), nullptr, 0);
  return ir::signedI32(static_cast<uint32_t>(magnitude));
}

int32_t ConstEvaluator::evaluate(SysYParser::ConstExpContext *expr) const {
  return requireConstant(eval(expr->addExp()));
}

int32_t ConstEvaluator::evaluate(SysYParser::ExpContext *expr) const {
  return requireConstant(tryEvaluate(expr));
}

std::optional<int32_t>
ConstEvaluator::tryEvaluate(SysYParser::ExpContext *expr) const {
  return eval(expr->addExp());
}

std::optional<int32_t>
ConstEvaluator::eval(SysYParser::AddExpContext *expr) const {
  if (expr->children.size() == 1)
    return eval(expr->mulExp(0));
  auto terms = expr->mulExp();
  auto value = eval(terms.front());
  for (size_t i = 1; value && i < terms.size(); ++i) {
    auto rhs = eval(terms[i]);
    if (!rhs)
      return {};
    const uint32_t left = *value;
    const uint32_t right = *rhs;
    const auto op = expr->children[2 * i - 1]->getText();
    value = ir::signedI32(op == "+" ? left + right : left - right);
  }
  return value;
}

std::optional<int32_t>
ConstEvaluator::eval(SysYParser::MulExpContext *expr) const {
  if (expr->children.size() == 1)
    return eval(expr->unaryExp(0));
  auto terms = expr->unaryExp();
  auto value = eval(terms.front());
  for (size_t i = 1; value && i < terms.size(); ++i) {
    auto rhs = eval(terms[i]);
    if (!rhs)
      return {};
    // Widen first so INT_MIN / -1 and all i32 products fit before wrapping.
    const int64_t lhs = *value;
    const auto op = expr->children[2 * i - 1]->getText();
    if (op != "*" && *rhs == 0)
      return {};
    int64_t result;
    if (op == "*")
      result = lhs * *rhs;
    else if (op == "/")
      result = lhs / *rhs;
    else
      result = lhs % *rhs;
    value = ir::signedI32(static_cast<uint32_t>(result));
  }
  return value;
}

std::optional<int32_t>
ConstEvaluator::eval(SysYParser::UnaryExpContext *expr) const {
  if (auto *inner = expr->unaryExp()) {
    while (auto *next = inner->unaryExp())
      inner = next;
    auto operand = eval(inner);
    if (!operand)
      return {};
    while (inner != expr) {
      inner = static_cast<SysYParser::UnaryExpContext *>(inner->parent);
      auto *op = inner->unaryOp();
      if (op->NOT())
        operand = !*operand;
      else if (op->MINUS())
        operand = ir::signedI32(0u - static_cast<uint32_t>(*operand));
    }
    return operand;
  }
  auto *primary = expr->primaryExp();
  if (!primary)
    return {}; // Function call.
  if (auto *nested = primary->exp())
    return tryEvaluate(nested);
  if (auto *number = primary->number())
    return literal(number);
  return eval(primary->lVal());
}

std::optional<int32_t>
ConstEvaluator::eval(SysYParser::LValContext *lval) const {
  const auto &symbol = symbols_.lookupVar(lval->IDENT()->getText());
  auto indices = lval->exp();
  if (!symbol.isConst || symbol.dims.size() != indices.size())
    return {};
  if (indices.empty())
    return symbol.constVal;
  size_t offset = 0;
  for (size_t i = 0; i < indices.size(); ++i) {
    auto index = tryEvaluate(indices[i]);
    if (!index || *index < 0 || static_cast<size_t>(*index) >= symbol.dims[i])
      return {};
    offset = offset * symbol.dims[i] + *index;
  }
  return symbol.constArrayValues.at(offset);
}

} // namespace sysy::frontend
