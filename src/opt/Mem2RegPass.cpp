#include "Mem2RegPass.h"
#include "DeadCodeElimPass.h"
#include "ir/Module.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sysy::opt {
using namespace ir;

namespace {

using Blocks = std::vector<BasicBlock *>;
using BlockIds = std::vector<size_t>;

void postorder(BasicBlock *block, std::unordered_set<BasicBlock *> &seen,
               Blocks &order) {
  if (!seen.insert(block).second)
    return;
  for (auto *succ : block->getSuccessors())
    postorder(succ, seen, order);
  order.push_back(block);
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

struct Dominators {
  Blocks blocks;
  std::vector<BlockIds> preds;
  std::vector<BlockIds> children;
  std::vector<BlockIds> frontier;
  std::unordered_map<BasicBlock *, size_t> index;

  explicit Dominators(const Blocks &order)
      : blocks(order.rbegin(), order.rend()),
        preds(blocks.size()),
        children(blocks.size()),
        frontier(blocks.size()) {
    for (size_t i = 0; i < blocks.size(); ++i)
      index.emplace(blocks[i], i);
    for (size_t i = 0; i < blocks.size(); ++i) {
      for (auto *succ : blocks[i]->getSuccessors())
        preds[index.at(succ)].push_back(i);
    }

    const auto idom = immediateDominators(preds);
    for (size_t i = 1; i < blocks.size(); ++i) {
      children[idom[i]].push_back(i);
      if (preds[i].size() < 2)
        continue;
      // For each join, walk only the unvisited part of each ancestor chain.
      for (auto pred : preds[i]) {
        while (pred != idom[i]) {
          auto &joins = frontier[pred];
          if (!joins.empty() && joins.back() == i)
            break;
          joins.push_back(i);
          pred = idom[pred];
        }
      }
    }
  }
};

bool isPromotable(const AllocaInst &slot) {
  auto *type = slot.getAllocatedType();
  if (!type->isInt32() && !type->isPointer())
    return false;
  for (auto *user : slot.getUsers()) {
    if (dynamic_cast<LoadInst *>(user) && user->getOperand(0) == &slot)
      continue;
    if (dynamic_cast<StoreInst *>(user) && user->getOperand(1) == &slot &&
        user->getOperand(0) != &slot)
      continue;
    return false;
  }
  return true;
}

struct Slot {
  AllocaInst *alloca;
  std::vector<Value *> values;
  // Visit definitions in a stable order so phi names remain reproducible.
  std::set<size_t> definitions;
  std::unordered_set<size_t> liveIn;
};

class Promotion {
public:
  Promotion(const Dominators &dom, Module &module)
      : dom_(dom), merges_(dom.blocks.size()) {
    for (auto &inst : dom.blocks.front()->getInstructions()) {
      auto *alloca = dynamic_cast<AllocaInst *>(inst.get());
      if (!alloca || !isPromotable(*alloca))
        continue;
      auto *type = alloca->getAllocatedType();
      Value *zero = type->isPointer()
                        ? static_cast<Value *>(module.getZero(type))
                        : module.getContext().getInt32(0);
      slotIndex_.emplace(alloca, slots_.size());
      slots_.push_back({alloca, {zero}, {}, {}});
    }
  }

  bool run() {
    if (slots_.empty())
      return false;
    collectAccesses();
    for (size_t i = 0; i < slots_.size(); ++i) {
      propagateLiveness(slots_[i]);
      placePhis(i);
    }
    rename(0);
    for (auto &slot : slots_)
      slot.alloca->eraseFromParent();
    return true;
  }

private:
  std::optional<size_t> accessedSlot(const Instruction &inst) const {
    const auto op = inst.getOpCode();
    if (op != OpCode::Load && op != OpCode::Store)
      return std::nullopt;
    auto *address = inst.getOperand(op == OpCode::Store ? 1 : 0);
    auto it = slotIndex_.find(address);
    if (it == slotIndex_.end())
      return std::nullopt;
    return it->second;
  }

  void collectAccesses() {
    // A load before the block's first store needs the incoming value.
    for (size_t i = 0; i < dom_.blocks.size(); ++i) {
      for (auto &inst : dom_.blocks[i]->getInstructions()) {
        auto slotId = accessedSlot(*inst);
        if (!slotId)
          continue;
        auto &slot = slots_[*slotId];
        if (inst->getOpCode() == OpCode::Store)
          slot.definitions.insert(i);
        else if (!slot.definitions.count(i))
          slot.liveIn.insert(i);
      }
    }
  }

  void propagateLiveness(Slot &slot) const {
    BlockIds work(slot.liveIn.begin(), slot.liveIn.end());
    while (!work.empty()) {
      auto i = work.back();
      work.pop_back();
      for (auto pred : dom_.preds[i]) {
        if (!slot.definitions.count(pred) && slot.liveIn.insert(pred).second)
          work.push_back(pred);
      }
    }
  }

  void placePhis(size_t slotId) {
    const auto &slot = slots_[slotId];
    BlockIds work(slot.definitions.begin(), slot.definitions.end());
    std::unordered_set<size_t> placed;
    while (!work.empty()) {
      auto i = work.back();
      work.pop_back();
      for (auto join : dom_.frontier[i]) {
        if (!slot.liveIn.count(join) || !placed.insert(join).second)
          continue;
        auto *block = dom_.blocks[join];
        auto phi =
            std::make_unique<PhiInst>(slot.alloca->getAllocatedType(),
                                      block->getParent()->nextValueName());
        merges_[join].emplace_back(phi.get(), slotId);
        block->insertFront(std::move(phi));
        // A new phi can itself require phis at further joins.
        if (!slot.definitions.count(join))
          work.push_back(join);
      }
    }
  }

  // A definition stays on its slot's stack for the entire dominated subtree.
  void rename(size_t blockId) {
    auto *block = dom_.blocks[blockId];
    std::vector<size_t> pushed;
    auto define = [&](size_t slotId, Value *value) {
      slots_[slotId].values.push_back(value);
      pushed.push_back(slotId);
    };
    for (auto [phi, slotId] : merges_[blockId])
      define(slotId, phi);

    std::vector<Instruction *> erased;
    for (auto &inst : block->getInstructions()) {
      auto slotId = accessedSlot(*inst);
      if (!slotId)
        continue;
      if (inst->getOpCode() == OpCode::Load)
        inst->replaceAllUsesWith(slots_[*slotId].values.back());
      else
        define(*slotId, inst->getOperand(0));
      erased.push_back(inst.get());
    }
    for (auto *inst : erased)
      inst->eraseFromParent();

    for (auto *succ : block->getSuccessors()) {
      for (auto [phi, slotId] : merges_[dom_.index.at(succ)])
        phi->addIncoming(slots_[slotId].values.back(), block);
    }
    for (auto child : dom_.children[blockId])
      rename(child);
    for (auto slotId : pushed)
      slots_[slotId].values.pop_back();
  }

  using Merge = std::pair<PhiInst *, size_t>;
  const Dominators &dom_;
  std::vector<Slot> slots_;
  std::unordered_map<Value *, size_t> slotIndex_;
  std::vector<std::vector<Merge>> merges_;
};

bool promote(Function &function, Module &module) {
  bool changed = false;
  Blocks order;
  std::unordered_set<BasicBlock *> seen;
  postorder(function.getEntryBlock(), seen, order);
  if (order.size() != function.getBlocks().size())
    changed |= DeadCodeElimPass::pruneUnreachable(function);

  // Merge parallel edges before computing predecessors and phi inputs.
  for (auto *block : order) {
    auto *br = dynamic_cast<BranchInst *>(block->getTerminator());
    if (br && br->isConditional() &&
        br->getSuccessors()[0] == br->getSuccessors()[1]) {
      br->takeSuccessor(0);
      changed = true;
    }
  }
  const Dominators dom(order);
  changed |= Promotion(dom, module).run();
  return changed;
}

} // namespace

bool Mem2RegPass::run(Module &module) {
  bool changed = false;
  for (auto &function : module.getFunctions()) {
    if (!function->isDeclaration())
      changed |= promote(*function, module);
  }
  return changed;
}

} // namespace sysy::opt
