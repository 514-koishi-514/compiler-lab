#pragma once

#include "Pass.h"

namespace sysy::ir {
class Function;
}

namespace sysy::opt {
class DeadCodeElimPass final : public Pass {
public:
  std::string getName() const override { return "DeadCodeElim"; }
  static bool pruneUnreachable(ir::Function &function);
  bool run(ir::Module &module) override;
};
} // namespace sysy::opt
