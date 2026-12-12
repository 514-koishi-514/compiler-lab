#pragma once

#include "Pass.h"

#include <memory>
#include <vector>

namespace sysy::opt {

// Owns an ordered pipeline. Each pass sees the previous pass's updated IR.
class PassManager {
public:
  void addPass(std::unique_ptr<Pass> pass);
  bool run(ir::Module &module);
  static PassManager createDefaultPipeline();

private:
  std::vector<std::unique_ptr<Pass>> passes_;
};

} // namespace sysy::opt
