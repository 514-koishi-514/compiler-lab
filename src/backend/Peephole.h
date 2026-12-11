#pragma once

namespace sysy::backend {

struct MModule;

class Peephole {
public:
  static void run(MModule &module);
};

} // namespace sysy::backend
