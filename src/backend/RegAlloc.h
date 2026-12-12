#pragma once

namespace sysy::backend {

struct MModule;

// Assign virtual registers with linear scan, then rewrite spills and record
// which callee-saved registers the prologue must preserve.
class RegAlloc {
public:
  static void run(MModule &module);
};

} // namespace sysy::backend
