#pragma once

#include "Pass.h"

namespace sysy::opt {

// Folds integer expressions, redundant phis and constant branches in one scan.
class ConstFoldPass final : public Pass {
public:
  std::string getName() const override { return "ConstFold"; }
  bool run(ir::Module &module) override;
};

} // namespace sysy::opt
