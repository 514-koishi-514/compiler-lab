#pragma once

#include "SysYParser.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sysy::ir {
class Constant;
class Module;
class Type;
} // namespace sysy::ir

namespace sysy::frontend {

class ConstEvaluator;

// Map nested braces to row-major slots. Omitted elements become zero or a
// null expression, so both forms of initializer share the same layout.
class InitValFlattener {
public:
  static std::vector<int32_t> flatten(SysYParser::ConstInitValContext *init,
                                      const std::vector<size_t> &dims,
                                      const ConstEvaluator &evaluator);
  static std::vector<SysYParser::ExpContext *>
  flatten(SysYParser::InitValContext *init, const std::vector<size_t> &dims);
  static ir::Constant *buildConstant(ir::Module &module, ir::Type *type,
                                     const std::vector<int32_t> &values);
};

} // namespace sysy::frontend
