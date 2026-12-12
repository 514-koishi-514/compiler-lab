#include "Dominators.h"
#include "ir/BasicBlock.h"

#include <algorithm>
#include <unordered_set>

namespace sysy::opt {
using namespace ir;

namespace {

void postorder(BasicBlock *entry, std::vector<BasicBlock *> &order) {
  struct Step {
    BasicBlock *block;
    bool exiting;
  };
  std::unordered_set<BasicBlock *> seen;
  std::vector<Step> pending{{entry, false}};
  while (!pending.empty()) {
    auto [block, exiting] = pending.back();
    pending.pop_back();
    if (exiting) {
      order.push_back(block);
      continue;
    }
    // Mark on entry because an earlier subtree can reach a queued sibling.
    if (!seen.insert(block).second)
      continue;
    pending.push_back({block, true});
    const auto successors = block->getSuccessors();
    for (auto it = successors.rbegin(); it != successors.rend(); ++it)
      pending.push_back({*it, false});
  }
}

// Reverse-postorder numbers decrease along immediate dominator links.
size_t commonDominator(size_t left, size_t right, const BlockIds &idom) {
  while (left != right) {
    if (left > right)
      left = idom[left];
    else
      right = idom[right];
  }
  return left;
}

BlockIds immediateDominators(const std::vector<BlockIds> &preds) {
  const size_t unknown = preds.size();
  BlockIds idom(preds.size(), unknown);
  idom[0] = 0;
  bool changed;
  do {
    changed = false;
    for (size_t i = 1; i < preds.size(); ++i) {
      size_t common = unknown;
      for (auto pred : preds[i]) {
        if (idom[pred] == unknown)
          continue;
        common = common == unknown ? pred : commonDominator(common, pred, idom);
      }
      if (idom[i] != common) {
        idom[i] = common;
        changed = true;
      }
    }
  } while (changed);
  return idom;
}

} // namespace

Dominators::Dominators(BasicBlock *entry) {
  postorder(entry, blocks);
  std::reverse(blocks.begin(), blocks.end());
  preds.resize(blocks.size());
  children.resize(blocks.size());
  frontier.resize(blocks.size());
  for (size_t i = 0; i < blocks.size(); ++i)
    index.emplace(blocks[i], i);
  for (size_t i = 0; i < blocks.size(); ++i) {
    for (auto *succ : blocks[i]->getSuccessors()) {
      auto &incoming = preds[index.at(succ)];
      if (incoming.empty() || incoming.back() != i)
        incoming.push_back(i);
    }
  }

  idom_ = immediateDominators(preds);
  for (size_t i = 1; i < blocks.size(); ++i) {
    children[idom_[i]].push_back(i);
    if (preds[i].size() < 2)
      continue;
    // For each join, walk only the unvisited part of each ancestor chain.
    for (auto pred : preds[i]) {
      while (pred != idom_[i]) {
        auto &joins = frontier[pred];
        if (!joins.empty() && joins.back() == i)
          break;
        joins.push_back(i);
        pred = idom_[pred];
      }
    }
  }
}

bool Dominators::dominates(size_t ancestor, size_t block) const {
  while (block > ancestor)
    block = idom_[block];
  return block == ancestor;
}

} // namespace sysy::opt
