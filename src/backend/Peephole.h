#pragma once

namespace sysy::backend {

struct MModule;

// Remove redundant moves, arithmetic and fallthrough jumps after allocation.
class Peephole {
public:
  static void run(MModule &module);
};

} // namespace sysy::backend
