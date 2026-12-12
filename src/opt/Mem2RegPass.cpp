#include "Mem2RegPass.h"
#include "DeadCodeElimPass.h"
#include "Dominators.h"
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
    rename();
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
  void rename() {
    std::vector<size_t> pushed;
    auto enter = [&](size_t id) {
      const size_t start = pushed.size();
      renameBlock(id, pushed);
      return start;
    };
    auto exit = [&](size_t start) {
      while (pushed.size() > start) {
        slots_[pushed.back()].values.pop_back();
        pushed.pop_back();
      }
    };
    dom_.walkTree<size_t>(enter, exit);
  }

  void renameBlock(size_t blockId, std::vector<size_t> &pushed) {
    auto *block = dom_.blocks[blockId];
    auto define = [&](size_t slotId, Value *value) {
      slots_[slotId].values.push_back(value);
      pushed.push_back(slotId);
    };
    for (auto [phi, slotId] : merges_[blockId])
      define(slotId, phi);

    std::unordered_set<Instruction *> erased;
    for (auto &inst : block->getInstructions()) {
      auto slotId = accessedSlot(*inst);
      if (!slotId)
        continue;
      if (inst->getOpCode() == OpCode::Load)
        inst->replaceAllUsesWith(slots_[*slotId].values.back());
      else
        define(*slotId, inst->getOperand(0));
      erased.insert(inst.get());
    }
    block->eraseInsts(erased);

    for (auto *succ : block->getSuccessors()) {
      for (auto [phi, slotId] : merges_[dom_.index.at(succ)])
        phi->addIncoming(slots_[slotId].values.back(), block);
    }
  }

  using Merge = std::pair<PhiInst *, size_t>;
  const Dominators &dom_;
  std::vector<Slot> slots_;
  std::unordered_map<Value *, size_t> slotIndex_;
  std::vector<std::vector<Merge>> merges_;
};

bool promote(Function &function, Module &module) {
  bool changed = false;
  const Dominators dom(function.getEntryBlock());
  if (dom.blocks.size() != function.getBlocks().size())
    changed |= DeadCodeElimPass::pruneUnreachable(function);

  // Merge parallel edges before populating phi inputs.
  for (auto *block : dom.blocks) {
    auto *br = dynamic_cast<BranchInst *>(block->getTerminator());
    if (br && br->isConditional() &&
        br->getSuccessors()[0] == br->getSuccessors()[1]) {
      br->takeSuccessor(0);
      changed = true;
    }
  }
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
