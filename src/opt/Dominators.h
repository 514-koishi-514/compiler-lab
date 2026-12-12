#pragma once

#include <cstddef>
#include <unordered_map>
#include <vector>

namespace sysy::ir {
class BasicBlock;
}

namespace sysy::opt {

using BlockIds = std::vector<size_t>;

// The entry is block 0. Every other block follows its immediate dominator in
// reverse postorder. Unreachable blocks are omitted.
struct Dominators {
  explicit Dominators(ir::BasicBlock *entry);
  bool dominates(size_t ancestor, size_t block) const;

  std::vector<ir::BasicBlock *> blocks;
  std::unordered_map<ir::BasicBlock *, size_t> index;
  std::vector<BlockIds> preds, children, frontier;

private:
  BlockIds idom_;
};

} // namespace sysy::opt
