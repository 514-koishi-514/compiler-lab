#pragma once

#include <iosfwd>

namespace sysy::backend {
struct MModule;

class MasmEmitter {
public:
  static void emit(const MModule &module, std::ostream &out);
};
} // namespace sysy::backend
