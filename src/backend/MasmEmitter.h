#pragma once

#include <iosfwd>

namespace sysy::backend {

struct MModule;

// Print allocated machine IR with Win32 frame setup and MASM data directives.
class MasmEmitter {
public:
  static void emit(const MModule &module, std::ostream &out);
};

} // namespace sysy::backend
