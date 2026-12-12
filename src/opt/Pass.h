#pragma once

#include <string>

namespace sysy::ir {
class Module;
}

namespace sysy::opt {

// Passes mutate the module in place and report whether the IR changed.
class Pass {
public:
  virtual ~Pass() = default;
  virtual std::string getName() const = 0;
  virtual bool run(ir::Module &module) = 0;
};

} // namespace sysy::opt
