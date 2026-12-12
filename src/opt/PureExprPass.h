#pragma once

#include "Pass.h"

namespace sysy::opt {

// Hoist loop invariants and reuse pure expressions along dominator paths.
class PureExprPass final : public Pass {
public:
  std::string getName() const override { return "PureExpr"; }
  bool run(ir::Module &module) override;
};

} // namespace sysy::opt
