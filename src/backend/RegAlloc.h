#pragma once

namespace sysy::backend {

struct MModule;

// Assign virtual registers by spill cost, then rewrite spills and record
// which callee-saved registers the prologue must preserve.
class RegAlloc {
public:
  static void run(MModule &module);
};

} // namespace sysy::backend
