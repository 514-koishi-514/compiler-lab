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

  // Save the state returned by enter until the entire subtree has been
  // visited. Advancing one child at a time preserves the original DFS order.
  template <class Scope, class Enter, class Exit>
  void walkTree(Enter enter, Exit exit) const {
    struct Frame {
      size_t id;
      Scope scope;
      size_t nextChild = 0;
    };
    std::vector<Frame> path{{0, enter(0)}};
    while (!path.empty()) {
      auto &frame = path.back();
      const auto &childIds = children[frame.id];
      if (frame.nextChild == childIds.size()) {
        exit(frame.scope);
        path.pop_back();
      } else {
        auto child = childIds[frame.nextChild++];
        path.push_back({child, enter(child)});
      }
    }
  }

  std::vector<ir::BasicBlock *> blocks;
  std::unordered_map<ir::BasicBlock *, size_t> index;
  std::vector<BlockIds> preds, children, frontier;

private:
  BlockIds idom_;
};

} // namespace sysy::opt
