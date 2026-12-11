#pragma once

#include "ConstEvaluator.h"
#include "ir/Module.h"

namespace sysy::frontend {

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
