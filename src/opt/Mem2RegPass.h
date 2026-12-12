#pragma once

#include "Pass.h"

namespace sysy::opt {

// Promotes non-escaping scalar slots to SSA, inserting phis only at live joins.
class Mem2RegPass final : public Pass {
public:
  std::string getName() const override { return "Mem2Reg"; }
  bool run(ir::Module &module) override;
};

} // namespace sysy::opt
