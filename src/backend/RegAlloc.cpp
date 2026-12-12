#include "RegAlloc.h"
#include "MachineIR.h"

#include <algorithm>
#include <array>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace sysy::backend {
namespace {

constexpr std::array<PhysReg, 6> allocatable = {PhysReg::EAX, PhysReg::ECX,
                                                PhysReg::EDX, PhysReg::EBX,
                                                PhysReg::ESI, PhysReg::EDI};
constexpr size_t physicalCount = static_cast<size_t>(PhysReg::ESP) + 1;

unsigned bit(PhysReg reg) {
  return 1u << static_cast<unsigned>(reg);
}

// Number physical and virtual registers together for the CFG dataflow.
size_t number(MReg reg) {
  return reg.isVirtual ? physicalCount + reg.id : reg.id;
}

// Reverse postorder keeps loops together. Visit the false arm first so the
// true arm (typically the loop body) is usually the layout successor.
void layoutBlocks(MFunction &function) {
  auto &blocks = function.blocks;
  if (blocks.size() < 2)
    return;
  std::vector<size_t> index(blocks.size(), blocks.size());
  std::vector<MBasicBlock> ordered;
  ordered.reserve(blocks.size());
  struct Step {
    size_t block;
    bool exiting;
  };
  std::vector<Step> pending{{0, false}};
  while (!pending.empty()) {
    auto [i, exiting] = pending.back();
    pending.pop_back();
    if (exiting) {
      index[i] = ordered.size();
      ordered.push_back(std::move(blocks[i]));
      continue;
    }
    if (index[i] != blocks.size())
      continue;
    index[i] = 0;
    pending.push_back({i, true});
    for (auto succ : blocks[i].successors)
      pending.push_back({succ, false});
  }
  std::reverse(ordered.begin(), ordered.end());
  for (auto &block : ordered)
    for (auto &succ : block.successors)
      succ = ordered.size() - 1 - index[succ];
  blocks = std::move(ordered);
}

struct BlockLiveness {
  size_t start = 0;
  size_t end = 0;
  std::set<size_t> def, liveIn, liveOut;
  std::vector<size_t> preds;
};

std::vector<BlockLiveness> computeLiveness(const MFunction &function) {
  std::vector<BlockLiveness> blocks(function.blocks.size());
  std::vector<std::pair<size_t, size_t>> worklist;
  auto markLiveIn = [&](size_t index, size_t id) {
    auto &block = blocks[index];
    if (!block.def.count(id) && block.liveIn.insert(id).second)
      worklist.emplace_back(index, id);
  };

  size_t position = 0;
  for (size_t i = 0; i < blocks.size(); ++i) {
    const auto &source = function.blocks[i];
    auto &block = blocks[i];
    // Empty blocks still have one position for values live through them.
    block.start = position;
    position += std::max<size_t>(1, source.insts.size());
    block.end = position - 1;
    for (auto successor : source.successors)
      blocks.at(successor).preds.push_back(i);

    // A use before the first definition needs the incoming value.
    for (const auto &inst : source.insts) {
      for (auto reg : inst.uses())
        markLiveIn(i, number(reg));
      for (auto reg : inst.defs())
        block.def.insert(number(reg));
    }
  }

  // Propagate each new live-in once per edge, stopping at definitions.
  while (!worklist.empty()) {
    auto [i, id] = worklist.back();
    worklist.pop_back();
    for (auto pred : blocks[i].preds) {
      if (blocks[pred].liveOut.insert(id).second)
        markLiveIn(pred, id);
    }
  }
  return blocks;
}

// In reverse postorder, every natural back edge points to an earlier
// header (or itself). Walking backwards from its latches also checks
// dominance: reaching an earlier block without passing through the header
// would give a path from entry bypassing it. Count each header only once.
std::vector<unsigned> loopWeights(const std::vector<BlockLiveness> &blocks) {
  std::vector<unsigned> weights(blocks.size(), 1);
  std::vector<size_t> seen(blocks.size(), blocks.size());
  std::vector<size_t> body;
  for (size_t header = 0; header < blocks.size(); ++header) {
    body.clear();
    auto add = [&](size_t id) {
      if (seen[id] != header) {
        seen[id] = header;
        body.push_back(id);
      }
    };
    for (auto pred : blocks[header].preds)
      if (pred >= header)
        add(pred);
    if (body.empty())
      continue;
    add(header);
    bool dominated = true;
    for (size_t j = 0; j < body.size() && dominated; ++j) {
      if (body[j] == header)
        continue;
      for (auto pred : blocks[body[j]].preds) {
        if (pred < header)
          dominated = false;
        add(pred);
      }
    }
    if (dominated)
      for (auto id : body)
        weights[id] = std::min(10000u, weights[id] * 10);
  }
  return weights;
}

struct Interval {
  size_t first = std::numeric_limits<size_t>::max();
  size_t last = 0;
  std::optional<PhysReg> reg;
  int32_t spillOffset = 0;
  size_t definitions = 0;
  uint64_t weight = 0;
  std::vector<std::pair<Interval *, unsigned>> copies;

  // Read and write halves of an instruction have separate positions. A
  // dying source can share its register with the new destination. Keeping
  // the holes at redefinitions is essential for loop-carried phi copies.
  std::vector<std::pair<size_t, size_t>> ranges;
  void addRange(size_t begin, size_t end) {
    ranges.emplace_back(begin, end);
    first = std::min(first, begin / 2);
    last = std::max(last, end / 2);
  }

  MOperand spillSlot() const { return MOperand::stack(spillOffset); }
};

unsigned fixedRegisters(const std::vector<MReg> &regs) {
  unsigned result = 0;
  for (auto reg : regs) {
    if (!reg.isVirtual)
      result |= bit(static_cast<PhysReg>(reg.id));
  }
  return result;
}

class IntervalAllocator {
public:
  explicit IntervalAllocator(MFunction &function)
      : function_(function), intervals_(function.vregCount) {}

  void run();

private:
  void buildIntervals();
  void assignRegisters();
  void foldSpill(MInst &inst) const;
  void rewrite(MInst inst, unsigned live, std::vector<MInst> &output);
  MOperand backupSlot(PhysReg reg);

  MFunction &function_;
  std::vector<Interval> intervals_;
  // Initially describes fixed register interference. After allocation it also
  // includes assigned virtual registers, for choosing spill scratch registers.
  std::vector<unsigned> occupied_;
  std::array<std::optional<MOperand>, allocatable.size()> backups_{};
};

void IntervalAllocator::buildIntervals() {
  const auto blocks = computeLiveness(function_);
  const auto weights = loopWeights(blocks);
  std::vector<std::optional<size_t>> ends(intervals_.size());
  auto use = [&](size_t id, size_t pos) {
    if (!ends[id])
      ends[id] = pos;
  };
  auto define = [&](size_t id, size_t pos) {
    intervals_[id].addRange(pos, ends[id].value_or(pos));
    ends[id].reset();
  };

  for (size_t i = 0; i < blocks.size(); ++i) {
    const auto &block = blocks[i];
    const auto &insts = function_.blocks[i].insts;
    occupied_.resize(block.end + 1);
    unsigned liveFixed = 0;
    for (auto id : block.liveOut) {
      if (id >= physicalCount)
        use(id - physicalCount, 2 * block.end + 1);
      else
        liveFixed |= bit(static_cast<PhysReg>(id));
    }
    occupied_[block.end] = liveFixed;
    for (size_t j = insts.size(); j-- > 0;) {
      const size_t position = block.start + j;
      const auto &inst = insts[j];
      const auto defs = inst.defs(), uses = inst.uses();
      for (auto reg : defs) {
        if (reg.isVirtual) {
          define(reg.id, 2 * position + 1);
          ++intervals_[reg.id].definitions;
          intervals_[reg.id].weight += weights[i];
        }
      }
      for (auto reg : uses) {
        if (reg.isVirtual) {
          use(reg.id, 2 * position);
          intervals_[reg.id].weight += weights[i];
        }
      }
      const auto read = fixedRegisters(uses), written = fixedRegisters(defs);
      occupied_[position] = liveFixed | read | written;
      liveFixed = (liveFixed & ~written) | read;

      const auto &ops = inst.operands;
      // An address register cannot be folded into a stack operand. Spilling
      // one costs a separate reload and requires a scratch register.
      if (inst.op != MOpcode::Lea) {
        for (const auto &op : ops) {
          if (op.kind == OperandKind::Mem && op.reg.isVirtual)
            intervals_[op.reg.id].weight += 2 * weights[i];
          if (op.index && op.index->isVirtual)
            intervals_[op.index->id].weight += 2 * weights[i];
        }
      }
      if (inst.op == MOpcode::Mov && ops[0].kind == OperandKind::VirtualReg &&
          ops[1].kind == OperandKind::VirtualReg) {
        auto &dst = intervals_[ops[0].reg.id];
        auto &src = intervals_[ops[1].reg.id];
        dst.copies.emplace_back(&src, weights[i]);
        src.copies.emplace_back(&dst, weights[i]);
      }
    }
    for (auto id : block.liveIn)
      if (id >= physicalCount)
        define(id - physicalCount, 2 * block.start);
  }

  // CodeGen's incoming cdecl homes are immutable and never address-taken.
  // Only a single definition (the entry copy) may reuse such a home.
  if (blocks.empty())
    return;
  for (const auto &inst : function_.blocks.front().insts) {
    const auto &ops = inst.operands;
    if (inst.op != MOpcode::Mov || ops[0].kind != OperandKind::VirtualReg ||
        ops[1].kind != OperandKind::StackSlot || ops[1].value < 8)
      break;
    auto &arg = intervals_[ops[0].reg.id];
    if (arg.definitions == 1)
      arg.spillOffset = ops[1].value;
  }
}

void IntervalAllocator::assignRegisters() {
  std::vector<Interval *> order;
  for (auto &interval : intervals_)
    if (!interval.ranges.empty())
      order.push_back(&interval);

  // Allocate the most expensive spills first, breaking ties by earlier end.
  // Each physical register holds disjoint ranges indexed by their last point.
  // The first range ending at or after begin is the only possible conflict
  // we need to check. This also avoids constructing a dense interference graph.
  std::stable_sort(order.begin(), order.end(), [](auto *a, auto *b) {
    return a->weight != b->weight ? a->weight > b->weight : a->last < b->last;
  });
  std::array<std::map<size_t, size_t>, allocatable.size()> busy;
  for (size_t pos = 0; pos < occupied_.size(); ++pos)
    for (auto reg : allocatable)
      if (occupied_[pos] & bit(reg))
        busy[static_cast<size_t>(reg)].emplace(2 * pos + 1, 2 * pos);

  auto assign = [&](Interval *interval) {
    std::array<uint64_t, allocatable.size()> preference{};
    for (auto [partner, weight] : interval->copies)
      if (partner->reg)
        preference[static_cast<size_t>(*partner->reg)] += weight;

    const auto old = interval->reg;
    uint64_t best = old ? preference[static_cast<size_t>(*old)] : 0;
    for (auto reg : allocatable) {
      const auto r = static_cast<size_t>(reg);
      if (interval->reg && preference[r] <= best)
        continue;
      auto conflicts = [&](auto range) {
        auto it = busy[r].lower_bound(range.first);
        return it != busy[r].end() && it->second <= range.second;
      };
      if (std::none_of(interval->ranges.begin(), interval->ranges.end(),
                       conflicts)) {
        interval->reg = reg;
        best = preference[r];
      }
    }
    if (interval->reg == old)
      return;
    for (auto [begin, end] : interval->ranges) {
      if (old)
        busy[static_cast<size_t>(*old)].erase(end);
      busy[static_cast<size_t>(*interval->reg)].emplace(end, begin);
    }
  };
  for (auto *interval : order)
    assign(interval);
  // Revisit hints after both halves of loop-carried copies have a home.
  // Move only for a strict improvement, never displacing another value.
  for (auto *interval : order)
    if (!interval->reg || !interval->copies.empty())
      assign(interval);

  std::stable_sort(order.begin(), order.end(),
                   [](auto *a, auto *b) { return a->first < b->first; });

  // Reuse private spill slots in start order, never incoming arguments.
  using SpillSlot = std::pair<size_t, int32_t>; // Last use and frame offset.
  std::priority_queue<SpillSlot, std::vector<SpillSlot>,
                      std::greater<SpillSlot>>
      spillSlots;
  for (auto *interval : order) {
    if (interval->reg) {
      for (auto [begin, end] : interval->ranges)
        for (size_t pos = begin / 2; pos <= end / 2; ++pos)
          occupied_[pos] |= bit(*interval->reg);
      continue;
    }
    if (interval->spillOffset)
      continue;

    // Both endpoints are inclusive. Values used or defined by the same
    // instruction must keep distinct homes during scratch rewriting.
    if (!spillSlots.empty() && spillSlots.top().first < interval->first) {
      interval->spillOffset = spillSlots.top().second;
      spillSlots.pop();
    } else {
      interval->spillOffset = function_.allocateStack(4).value;
    }
    spillSlots.emplace(interval->last, interval->spillOffset);
  }
}

// Accesses to a spilled operand can often use its frame slot directly. x86
// permits at most one memory operand and requires registers in some positions.
bool acceptsMemory(const MInst &inst, size_t operand) {
  switch (inst.op) {
  case MOpcode::Mov:
  case MOpcode::Add:
  case MOpcode::Sub:
  case MOpcode::And:
  case MOpcode::Xor:
  case MOpcode::Cmp:
  case MOpcode::Push:
  case MOpcode::Pop:
  case MOpcode::Neg:
    return true;
  case MOpcode::Cmov:
    return operand == 1;
  case MOpcode::Imul:
    return inst.operands.size() == 1 || operand == 1;
  case MOpcode::Shl:
  case MOpcode::Shr:
  case MOpcode::Sar:
  case MOpcode::Test:
    return operand == 0;
  default:
    return false;
  }
}

void IntervalAllocator::foldSpill(MInst &inst) const {
  if (std::any_of(inst.operands.begin(), inst.operands.end(),
                  [](const MOperand &op) { return op.isMemory(); }))
    return;

  for (size_t i = 0; i < inst.operands.size(); ++i) {
    auto &operand = inst.operands[i];
    if (operand.kind == OperandKind::VirtualReg && acceptsMemory(inst, i)) {
      operand = intervals_[operand.reg.id].spillSlot();
      return;
    }
  }
}

template <class F>
void rewriteRegisters(MInst &inst, F replace) {
  for (auto &operand : inst.operands) {
    if (operand.kind == OperandKind::VirtualReg) {
      operand.reg = replace(operand.reg);
      if (!operand.reg.isVirtual)
        operand.kind = OperandKind::PhysicalReg;
    } else if (operand.kind == OperandKind::Mem) {
      operand.reg = replace(operand.reg);
    }
    if (operand.index)
      operand.index = replace(*operand.index);
  }
}

// Prefer a dead register. A live one can be borrowed unless the instruction
// itself needs it, including any scratch registers already selected.
PhysReg chooseScratch(unsigned reserved, unsigned live) {
  for (auto unavailable : {reserved | live, reserved}) {
    for (auto reg : allocatable) {
      if (!(unavailable & bit(reg)))
        return reg;
    }
  }
  throw std::logic_error(
      "x86 instruction requires too many simultaneous registers");
}

MOperand IntervalAllocator::backupSlot(PhysReg reg) {
  auto &slot = backups_[static_cast<size_t>(reg)];
  if (!slot)
    slot = function_.allocateStack(4);
  return *slot;
}

void IntervalAllocator::rewrite(MInst inst, unsigned live,
                                std::vector<MInst> &out) {
  rewriteRegisters(inst, [&](MReg operand) {
    if (operand.isVirtual && intervals_[operand.id].reg)
      return MReg::phys(*intervals_[operand.id].reg);
    return operand;
  });
  if (inst.op == MOpcode::Mov &&
      inst.operands[0].kind == OperandKind::VirtualReg &&
      intervals_[inst.operands[0].reg.id].spillOffset > 0)
    return; // The argument already resides in its spill slot.
  foldSpill(inst);

  const auto uses = inst.uses();
  const auto defs = inst.defs();
  unsigned reserved = fixedRegisters(uses) | fixedRegisters(defs);
  std::vector<std::pair<MReg, PhysReg>> scratches;
  rewriteRegisters(inst, [&](MReg operand) {
    if (!operand.isVirtual)
      return operand;
    for (auto [spilled, reg] : scratches) {
      if (spilled == operand)
        return MReg::phys(reg);
    }

    const auto reg = chooseScratch(reserved, live);
    reserved |= bit(reg);
    scratches.emplace_back(operand, reg);
    // MOV preserves flags across spill loads, stores and borrowed registers.
    const auto temp = MOperand::physical(reg);
    if (live & bit(reg))
      out.push_back({MOpcode::Mov, {backupSlot(reg), temp}});
    if (std::find(uses.begin(), uses.end(), operand) != uses.end())
      out.push_back({MOpcode::Mov, {temp, intervals_[operand.id].spillSlot()}});
    return MReg::phys(reg);
  });

  out.push_back(std::move(inst));
  for (auto [spilled, reg] : scratches) {
    const auto temp = MOperand::physical(reg);
    if (std::find(defs.begin(), defs.end(), spilled) != defs.end())
      out.push_back({MOpcode::Mov, {intervals_[spilled.id].spillSlot(), temp}});
    if (live & bit(reg))
      out.push_back({MOpcode::Mov, {temp, backupSlot(reg)}});
  }
}

void IntervalAllocator::run() {
  layoutBlocks(function_);
  buildIntervals();
  assignRegisters();
  size_t position = 0;
  unsigned modified = 0;
  for (auto &block : function_.blocks) {
    if (block.insts.empty()) {
      ++position;
      continue;
    }
    std::vector<MInst> output;
    output.reserve(block.insts.size());
    for (auto &inst : block.insts)
      rewrite(std::move(inst), occupied_[position++], output);
    for (const auto &inst : output)
      modified |= fixedRegisters(inst.defs());
    block.insts = std::move(output);
  }
  for (auto reg : {PhysReg::EBX, PhysReg::ESI, PhysReg::EDI}) {
    if (modified & bit(reg))
      function_.savedRegs.push_back(reg);
  }
}

} // namespace

void RegAlloc::run(MModule &module) {
  for (auto &function : module.functions)
    IntervalAllocator(function).run();
}

} // namespace sysy::backend
