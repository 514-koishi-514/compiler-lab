#pragma once

namespace sysy::backend {

struct MModule;

class RegAlloc {
public:
  static void run(MModule &module);
};

} // namespace sysy::backend
