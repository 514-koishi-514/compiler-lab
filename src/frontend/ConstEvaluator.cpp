#include "ConstEvaluator.h"
#include <stdexcept>

namespace sysy::frontend {
namespace {
int32_t requireConstant(std::optional<int32_t> value) {
  if (!value)
    throw std::invalid_argument("expected a constant integer expression");
  return *value;
}
} // namespace

int32_t ConstEvaluator::literal(SysYParser::NumberContext *number) {
  return static_cast<int32_t>(std::stoull(number->getText(), nullptr, 0));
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
  auto terms = expr->mulExp();
  auto value = eval(terms.front());
  for (size_t i = 1; value && i < terms.size(); ++i) {
    auto rhs = eval(terms[i]);
    if (!rhs)
      return {};
    int64_t lhs = *value;
    value = static_cast<int32_t>(
        expr->children[2 * i - 1]->getText() == "+" ? lhs + *rhs : lhs - *rhs);
  }
  return value;
}

std::optional<int32_t>
ConstEvaluator::eval(SysYParser::MulExpContext *expr) const {
  auto terms = expr->unaryExp();
  auto value = eval(terms.front());
  for (size_t i = 1; value && i < terms.size(); ++i) {
    auto rhs = eval(terms[i]);
    if (!rhs)
      return {};
    int64_t lhs = *value;
    auto op = expr->children[2 * i - 1]->getText();
    if (op == "*")
      value = static_cast<int32_t>(lhs * *rhs);
    else if (!*rhs)
      return {};
    else
      value = static_cast<int32_t>(op == "/" ? lhs / *rhs : lhs % *rhs);
  }
  return value;
}

std::optional<int32_t>
ConstEvaluator::eval(SysYParser::UnaryExpContext *expr) const {
  if (auto *op = expr->unaryOp()) {
    auto operand = eval(expr->unaryExp());
    if (!operand)
      return {};
    if (op->NOT())
      return !*operand;
    if (op->MINUS())
      return static_cast<int32_t>(-int64_t(*operand));
    return operand;
  }
  auto *primary = expr->primaryExp();
  if (!primary)
    return {}; // Function call.
  if (primary->exp())
    return tryEvaluate(primary->exp());
  if (primary->number())
    return literal(primary->number());
  auto *lval = primary->lVal();
  auto &symbol = symbols_.lookupVar(lval->IDENT()->getText());
  auto indices = lval->exp();
  if (!symbol.isConst || symbol.dims.size() != indices.size())
    return {};
  if (indices.empty())
    return symbol.constVal;
  size_t offset = 0;
  for (size_t i = 0; i < indices.size(); ++i) {
    auto index = tryEvaluate(indices[i]);
    if (!index)
      return {};
    if (*index < 0 || static_cast<size_t>(*index) >= symbol.dims[i])
      return {};
    offset = offset * symbol.dims[i] + *index;
  }
  return symbol.constArrayValues.at(offset);
}

} // namespace sysy::frontend
