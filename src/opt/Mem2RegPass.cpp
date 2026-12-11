#include "Mem2RegPass.h"
#include "DeadCodeElimPass.h"
#include <set>
#include "ir/Module.h"

namespace sysy::opt {
using namespace ir;
namespace {
using Blocks = std::vector<BasicBlock *>;

void postorder(BasicBlock *block, std::unordered_set<BasicBlock *> &seen,
               Blocks &order) {
  if (!seen.insert(block).second)
    return;
  for (auto *succ : block->getSuccessors())
    postorder(succ, seen, order);
  order.push_back(block);
}

// All indices are reverse-postorder numbers. Walking an idom link always
// decreases the index, so two ancestor chains can be intersected by rank.
struct Dominators {
  Blocks blocks;
  std::vector<std::vector<size_t>> preds, children, frontier;
  std::unordered_map<BasicBlock *, size_t> index;

  explicit Dominators(const Blocks &order)
      : blocks(order.rbegin(), order.rend()),
        preds(blocks.size()),
        children(blocks.size()),
        frontier(blocks.size()) {
    for (size_t i = 0; i < blocks.size(); ++i)
      index.emplace(blocks[i], i);
    for (size_t i = 0; i < blocks.size(); ++i)
      for (auto *succ : blocks[i]->getSuccessors())
        preds[index.at(succ)].push_back(i);

    size_t unknown = blocks.size();
    std::vector<size_t> idom(blocks.size(), unknown);
    idom[0] = 0;
    bool changed;
    do {
      changed = false;
      for (size_t i = 1; i < blocks.size(); ++i) {
        size_t common = unknown;
        for (auto pred : preds[i]) {
          if (idom[pred] == unknown)
            continue;
          if (common == unknown) {
            common = pred;
            continue;
          }
          while (common != pred) {
            if (pred > common)
              pred = idom[pred];
            else
              common = idom[common];
          }
        }
        if (idom[i] != common) {
          idom[i] = common;
          changed = true;
        }
      }
    } while (changed);

    for (size_t i = 1; i < blocks.size(); ++i) {
      children[idom[i]].push_back(i);
      if (preds[i].size() < 2)
        continue;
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

bool promotable(AllocaInst &slot) {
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
  std::set<size_t> definitions;
  std::unordered_set<size_t> liveIn;
};

struct Promotion {
  Dominators &dom;
  std::vector<Slot> slots;
  std::unordered_map<Value *, size_t> slotIndex;
  using Merge = std::pair<PhiInst *, size_t>;
  std::vector<std::vector<Merge>> merges;

  Promotion(Dominators &dom, Module &module)
      : dom(dom), merges(dom.blocks.size()) {
    for (auto &inst : dom.blocks.front()->getInstructions()) {
      auto *alloca = dynamic_cast<AllocaInst *>(inst.get());
      if (!alloca || !promotable(*alloca))
        continue;
      auto *type = alloca->getAllocatedType();
      Value *zero = type->isPointer()
                        ? static_cast<Value *>(module.getZero(type))
                        : module.getContext().getInt32(0);
      slotIndex.emplace(alloca, slots.size());
      slots.push_back({alloca, {zero}, {}, {}});
    }
  }

  void placePhis() {
    // A load before the block's first store needs the incoming value.
    for (size_t i = 0; i < dom.blocks.size(); ++i) {
      for (auto &inst : dom.blocks[i]->getInstructions()) {
        auto op = inst->getOpCode();
        if (op != OpCode::Load && op != OpCode::Store)
          continue;
        auto it = slotIndex.find(inst->getOperand(op == OpCode::Store ? 1 : 0));
        if (it == slotIndex.end())
          continue;
        auto &slot = slots[it->second];
        if (op == OpCode::Store)
          slot.definitions.insert(i);
        else if (!slot.definitions.count(i))
          slot.liveIn.insert(i);
      }
    }
    for (size_t s = 0; s < slots.size(); ++s) {
      auto &slot = slots[s];
      std::vector<size_t> work(slot.liveIn.begin(), slot.liveIn.end());
      while (!work.empty()) {
        auto i = work.back();
        work.pop_back();
        for (auto pred : dom.preds[i])
          if (!slot.definitions.count(pred) && slot.liveIn.insert(pred).second)
            work.push_back(pred);
      }
      work.assign(slot.definitions.begin(), slot.definitions.end());
      std::unordered_set<size_t> placed;
      while (!work.empty()) {
        auto i = work.back();
        work.pop_back();
        for (auto join : dom.frontier[i]) {
          if (!slot.liveIn.count(join) || !placed.insert(join).second)
            continue;
          auto *block = dom.blocks[join];
          auto phi =
              std::make_unique<PhiInst>(slot.alloca->getAllocatedType(),
                                        block->getParent()->nextValueName());
          merges[join].emplace_back(phi.get(), s);
          block->insertFront(std::move(phi));
          if (!slot.definitions.count(join))
            work.push_back(join);
        }
      }
    }
  }

  void rename(size_t i) {
    auto *block = dom.blocks[i];
    std::vector<size_t> pushed;
    auto define = [&](size_t s, Value *value) {
      slots[s].values.push_back(value);
      pushed.push_back(s);
    };
    for (auto [phi, s] : merges[i])
      define(s, phi);
    std::vector<Instruction *> erased;
    for (auto &inst : block->getInstructions()) {
      auto op = inst->getOpCode();
      if (op != OpCode::Load && op != OpCode::Store)
        continue;
      auto it = slotIndex.find(inst->getOperand(op == OpCode::Store ? 1 : 0));
      if (it == slotIndex.end())
        continue;
      auto s = it->second;
      if (op == OpCode::Load)
        inst->replaceAllUsesWith(slots[s].values.back());
      else
        define(s, inst->getOperand(0));
      erased.push_back(inst.get());
    }
    for (auto *inst : erased)
      inst->eraseFromParent();
    for (auto *succ : block->getSuccessors())
      for (auto [phi, s] : merges[dom.index.at(succ)])
        phi->addIncoming(slots[s].values.back(), block);
    for (auto child : dom.children[i])
      rename(child);
    for (auto s : pushed)
      slots[s].values.pop_back();
  }
};

bool promote(Function &function, Module &module) {
  bool changed = false;
  Blocks order;
  std::unordered_set<BasicBlock *> seen;
  postorder(function.getEntryBlock(), seen, order);
  if (order.size() != function.getBlocks().size())
    changed |= DeadCodeElimPass::pruneUnreachable(function);
  for (auto *block : order) {
    auto *br = dynamic_cast<BranchInst *>(block->getTerminator());
    if (br && br->isConditional() &&
        br->getSuccessors()[0] == br->getSuccessors()[1]) {
      br->takeSuccessor(0);
      changed = true;
    }
  }
  Dominators dom(order);
  Promotion promotion(dom, module);
  if (promotion.slots.empty())
    return changed;
  promotion.placePhis();
  promotion.rename(0);
  for (auto &slot : promotion.slots)
    slot.alloca->eraseFromParent();
  return true;
}
} // namespace

bool Mem2RegPass::run(Module &module) {
  bool changed = false;
  for (auto &function : module.getFunctions())
    if (!function->isDeclaration())
      changed |= promote(*function, module);
  return changed;
}
} // namespace sysy::opt
