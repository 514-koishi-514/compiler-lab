#pragma once

#include "Pass.h"

namespace sysy::opt {
class Mem2RegPass final : public Pass {
public:
  std::string getName() const override { return "Mem2Reg"; }
  bool run(ir::Module &module) override;
};
} // namespace sysy::opt
