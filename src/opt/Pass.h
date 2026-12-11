#pragma once

#include <string>

namespace sysy::ir {
class Module;
}

namespace sysy::opt {
class Pass {
public:
  virtual ~Pass() = default;
  virtual std::string getName() const = 0;
  virtual bool run(ir::Module &module) = 0;
};
} // namespace sysy::opt
