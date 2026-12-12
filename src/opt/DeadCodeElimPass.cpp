#include "DeadCodeElimPass.h"
#include "ir/Module.h"

#include <unordered_set>
#include <vector>

namespace sysy::opt {
using namespace ir;

namespace {

std::unordered_set<BasicBlock *> reachableBlocks(BasicBlock *entry) {
  std::unordered_set<BasicBlock *> reachable{entry};
  std::vector<BasicBlock *> pending{entry};
  while (!pending.empty()) {
    auto *block = pending.back();
    pending.pop_back();
    for (auto *succ : block->getSuccessors()) {
      if (reachable.insert(succ).second)
        pending.push_back(succ);
    }
  }
  return reachable;
}

bool isDead(const Instruction &inst) {
  const auto op = inst.getOpCode();
  return !inst.hasUses() && !inst.isTerminator() && op != OpCode::Store &&
         op != OpCode::Call;
}

bool removeDeadInstructions(Function &function) {
  std::vector<Instruction *> pending;
  for (auto &block : function.getBlocks()) {
    for (auto &inst : block->getInstructions()) {
      if (isDead(*inst))
        pending.push_back(inst.get());
    }
  }

  const bool changed = !pending.empty();
  while (!pending.empty()) {
    auto *inst = pending.back();
    pending.pop_back();
    // Repeated operands can lose their last use only once.
    std::unordered_set<Instruction *> definitions;
    for (auto *value : inst->getOperands()) {
      if (auto *def = dynamic_cast<Instruction *>(value))
        definitions.insert(def);
    }
    inst->dropAllReferences();
    for (auto *def : definitions) {
      if (isDead(*def))
        pending.push_back(def);
    }
    inst->eraseFromParent();
  }
  return changed;
}

} // namespace

bool DeadCodeElimPass::pruneUnreachable(Function &function) {
  auto *entry = function.getEntryBlock();
  if (!entry)
    return false;

  const auto reachable = reachableBlocks(entry);
  std::vector<BasicBlock *> dead;
  for (auto &block : function.getBlocks()) {
    if (reachable.count(block.get()))
      continue;
    dead.push_back(block.get());
    for (auto *succ : block->getSuccessors()) {
      if (!reachable.count(succ))
        continue;
      for (auto &inst : succ->getInstructions()) {
        auto *phi = dynamic_cast<PhiInst *>(inst.get());
        if (!phi)
          break;
        phi->removeIncomingBlock(block.get());
      }
    }
    block->dropAllReferences();
  }
  // All dead-to-dead uses are detached before destroying their definitions.
  for (auto *block : dead)
    function.eraseBasicBlock(block);
  return !dead.empty();
}

bool DeadCodeElimPass::run(Module &module) {
  bool changed = false;
  for (auto &function : module.getFunctions()) {
    if (function->isDeclaration())
      continue;
    changed |= pruneUnreachable(*function);
    changed |= removeDeadInstructions(*function);
  }
  return changed;
}

} // namespace sysy::opt
