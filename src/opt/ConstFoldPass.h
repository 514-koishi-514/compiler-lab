#pragma once

#include "Pass.h"

namespace sysy::opt {
class ConstFoldPass final : public Pass {
public:
  std::string getName() const override { return "ConstFold"; }
  bool run(ir::Module &module) override;
};
} // namespace sysy::opt
