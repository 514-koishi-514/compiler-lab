#pragma once

#include "Pass.h"

namespace sysy::ir {
class Function;
}

namespace sysy::opt {

// Removes unreachable blocks and follows def-use chains to discard unused code.
class DeadCodeElimPass final : public Pass {
public:
  std::string getName() const override { return "DeadCodeElim"; }
  bool run(ir::Module &module) override;

  // Repair incoming phi edges before freeing any unreachable definitions.
  static bool pruneUnreachable(ir::Function &function);
};

} // namespace sysy::opt
