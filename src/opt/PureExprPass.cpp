#include "PureExprPass.h"
#include "Dominators.h"
#include "ir/Module.h"

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <unordered_set>
#include <vector>

namespace sysy::opt {
using namespace ir;

namespace {

// Hoisting can execute an instruction even when the loop body never runs.
// Exclude memory reads and both exceptional cases of signed division.
bool canSpeculate(const Instruction &inst) {
  switch (inst.getOpCode()) {
  case OpCode::Add:
  case OpCode::Sub:
  case OpCode::Mul:
  case OpCode::ICmp:
  case OpCode::ZExt:
  case OpCode::GetElementPtr:
    return true;
  case OpCode::SDiv:
  case OpCode::SRem: {
    auto *d = dynamic_cast<ConstantInt *>(inst.getOperand(1));
    return d && !d->isZero() && d->getValue() != -1;
  }
  default:
    return false;
  }
}

// For a[i][j] with invariant i, compute the row address in the preheader.
// Keep the remaining indices on a GEP of that row, with a zero first step.
// Constant prefixes alone are already cheap address displacements.
bool splitGEP(BasicBlock &block, size_t index, size_t prefix,
              BasicBlock &preheader, IRContext &ctx) {
  const auto &inst = *block.getInstructions()[index];
  const auto &ops = inst.getOperands();
  if (inst.getOpCode() != OpCode::GetElementPtr || prefix < 2)
    return false;
  const auto split = ops.begin() + prefix;
  if (std::all_of(ops.begin() + 1, split,
                  [](Value *v) { return dynamic_cast<ConstantInt *>(v); }))
    return false;

  std::vector<Value *> outer(ops.begin() + 1, split);
  auto *row =
      preheader.insertBeforeTerminator(std::make_unique<GetElementPtrInst>(
          ctx, ops[0], outer, block.getParent()->nextValueName()));
  std::vector<Value *> inner{ctx.getInt32(0)};
  inner.insert(inner.end(), split, ops.end());
  block.replaceInst(index, std::make_unique<GetElementPtrInst>(ctx, row, inner,
                                                               inst.getName()));
  return true;
}

bool hoistLoop(const Dominators &dom, size_t header, IRContext &ctx) {
  if (dom.preds[header].size() < 2)
    return false;
  BasicBlock *preheader = nullptr;
  BlockIds pending;
  for (auto pred : dom.preds[header]) {
    if (dom.dominates(header, pred))
      pending.push_back(pred);
    else if (preheader)
      return false;
    else
      preheader = dom.blocks[pred];
  }
  if (!preheader || preheader->getSuccessors().size() != 1 || pending.empty())
    return false;

  // Walk backwards from all latches, stopping at the header. Sorting by RPO
  // visits invariant definitions before their users, even across blocks.
  std::set<size_t> body{header};
  while (!pending.empty()) {
    size_t id = pending.back();
    pending.pop_back();
    if (body.insert(id).second)
      pending.insert(pending.end(), dom.preds[id].begin(), dom.preds[id].end());
  }
  auto varies = [&](Value *value) {
    auto *def = dynamic_cast<Instruction *>(value);
    return def && body.count(dom.index.at(def->getParent()));
  };

  bool changed = false;
  for (auto id : body) {
    auto &block = *dom.blocks[id];
    const auto &insts = block.getInstructions();
    for (size_t i = 0; i < insts.size();) {
      if (canSpeculate(*insts[i])) {
        const auto &ops = insts[i]->getOperands();
        auto first = std::find_if(ops.begin(), ops.end(), varies);
        if (first == ops.end()) {
          preheader->moveBeforeTerminator(block, i);
          changed = true;
          continue;
        }
        changed |= splitGEP(block, i, first - ops.begin(), *preheader, ctx);
      }
      ++i;
    }
  }
  return changed;
}

struct Expression {
  OpCode op;
  ICmpPred predicate = ICmpPred::EQ;
  std::vector<Value *> operands;
  size_t memoryVersion = 0;

  Expression(const Instruction &inst, size_t version)
      : op(inst.getOpCode()), operands(inst.getOperands()) {
    if (op == OpCode::Load)
      memoryVersion = version;
    bool commutative = op == OpCode::Add || op == OpCode::Mul;
    if (auto *cmp = dynamic_cast<const ICmpInst *>(&inst)) {
      predicate = cmp->getPredicate();
      commutative = predicate == ICmpPred::EQ || predicate == ICmpPred::NE;
    }
    if (commutative && std::less<Value *>{}(operands[1], operands[0]))
      std::swap(operands[0], operands[1]);
  }

  bool operator<(const Expression &other) const {
    if (op != other.op)
      return op < other.op;
    if (predicate != other.predicate)
      return predicate < other.predicate;
    if (memoryVersion != other.memoryVersion)
      return memoryVersion < other.memoryVersion;
    return std::lexicographical_compare(
        operands.begin(), operands.end(), other.operands.begin(),
        other.operands.end(), std::less<Value *>{});
  }
};

class CSE {
public:
  explicit CSE(const Dominators &dom) : dom_(dom) {}
  bool visit();

private:
  bool visitBlock(size_t id, size_t &version);
  using Expressions = std::map<Expression, Instruction *>;
  const Dominators &dom_;
  Expressions available_;
  std::vector<Expressions::iterator> added_;
  size_t lastVersion_ = 0;
};

bool CSE::visit() {
  struct Scope {
    size_t version;
    size_t start;
  };
  size_t version = 0;
  bool changed = false;
  auto enter = [&](size_t id) {
    Scope incoming{version, added_.size()};
    changed |= visitBlock(id, version);
    return incoming;
  };
  auto exit = [&](Scope incoming) {
    version = incoming.version;
    while (added_.size() > incoming.start) {
      available_.erase(added_.back());
      added_.pop_back();
    }
  };
  dom_.walkTree<Scope>(enter, exit);
  return changed;
}

bool CSE::visitBlock(size_t id, size_t &version) {
  // Reuse loads only along a chain of single-predecessor blocks with no
  // possible clobber. Every join (including loop headers) starts anew.
  if (dom_.preds[id].size() > 1)
    version = ++lastVersion_;

  std::unordered_set<Instruction *> redundant;
  for (const auto &inst : dom_.blocks[id]->getInstructions()) {
    auto op = inst->getOpCode();
    if (op == OpCode::Store || op == OpCode::Call)
      version = ++lastVersion_;
    if (op != OpCode::Load && !canSpeculate(*inst))
      continue;
    auto [it, fresh] =
        available_.try_emplace(Expression(*inst, version), inst.get());
    if (fresh)
      added_.push_back(it);
    else {
      inst->replaceAllUsesWith(it->second);
      redundant.insert(inst.get());
    }
  }
  dom_.blocks[id]->eraseInsts(redundant);

  return !redundant.empty();
}

} // namespace

bool PureExprPass::run(Module &module) {
  bool changed = false;
  for (const auto &function : module.getFunctions()) {
    if (function->isDeclaration())
      continue;
    Dominators dom(function->getEntryBlock());
    // Visit inner loops first, allowing the outer loop to lift the same
    // definition farther. Neither transformation changes the CFG.
    for (size_t i = dom.blocks.size(); i-- > 1;)
      changed |= hoistLoop(dom, i, module.getContext());
    changed |= CSE(dom).visit();
  }
  return changed;
}

} // namespace sysy::opt
