#pragma once

#include <functional>
#include <iosfwd>

namespace sysy::ir {
class Module;
}

namespace sysy::backend {

// Emit 32-bit cdecl MASM without exposing machine IR or mutating the input.
void emitMasm(const ir::Module &module, std::ostream &out);

// Delay opening a file until lowering and allocation have succeeded.
void emitMasm(const ir::Module &module,
              const std::function<std::ostream &()> &openOutput);

} // namespace sysy::backend
