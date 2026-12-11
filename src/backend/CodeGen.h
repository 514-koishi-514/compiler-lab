#pragma once

#include "MachineIR.h"

namespace sysy::ir {
class Module;
}

namespace sysy::backend {
class CodeGen {
public:
  static MModule lower(const ir::Module &module);
};
} // namespace sysy::backend
