#pragma once

#include "MachineIR.h"

namespace sysy::ir {
class Module;
}

namespace sysy::backend {

// Select x86 instructions and resolve phi copies before register allocation.
class CodeGen {
public:
  static MModule lower(const ir::Module &module);
};

} // namespace sysy::backend
