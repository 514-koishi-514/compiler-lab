#include "RegAlloc.h"
#include "MachineIR.h"

#include <algorithm>
#include <array>
#include <functional>
#include <limits>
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

struct BlockLiveness {
  size_t start = 0;
  size_t end = 0;
  std::set<size_t> def, liveIn, liveOut;
};

std::vector<BlockLiveness> computeLiveness(const MFunction &function) {
  std::vector<BlockLiveness> blocks(function.blocks.size());
  std::vector<std::vector<size_t>> predecessors(blocks.size());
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
      predecessors.at(successor).push_back(i);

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
    for (auto pred : predecessors[i]) {
      if (blocks[pred].liveOut.insert(id).second)
        markLiveIn(pred, id);
    }
  }
  return blocks;
}

struct Interval {
  size_t first = std::numeric_limits<size_t>::max();
  size_t last = 0;
  std::optional<PhysReg> reg;
  int32_t spillOffset = 0;

  void extend(size_t position) {
    first = std::min(first, position);
    last = std::max(last, position);
  }

  bool intersects(const std::vector<size_t> &positions) const {
    auto it = std::lower_bound(positions.begin(), positions.end(), first);
    return it != positions.end() && *it <= last;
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

class LinearScan {
public:
  explicit LinearScan(MFunction &function)
      : function_(function), intervals_(function.vregCount) {}

  void run();

private:
  void buildIntervals();
  unsigned recordOperands(const std::vector<MReg> &regs, size_t position);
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

unsigned LinearScan::recordOperands(const std::vector<MReg> &regs,
                                    size_t position) {
  for (auto reg : regs) {
    if (reg.isVirtual)
      intervals_.at(reg.id).extend(position);
  }
  return fixedRegisters(regs);
}

void LinearScan::buildIntervals() {
  const auto blocks = computeLiveness(function_);
  for (size_t i = 0; i < blocks.size(); ++i) {
    const auto &block = blocks[i];
    const auto &insts = function_.blocks[i].insts;
    occupied_.resize(block.end + 1);

    // Extend to a boundary only for values live across that edge. Uses and
    // definitions below supply the exact endpoints inside the block.
    for (auto id : block.liveIn) {
      if (id >= physicalCount)
        intervals_.at(id - physicalCount).extend(block.start);
    }

    unsigned liveFixed = 0;
    for (auto id : block.liveOut) {
      if (id >= physicalCount)
        intervals_.at(id - physicalCount).extend(block.end);
      else
        liveFixed |= bit(static_cast<PhysReg>(id));
    }
    occupied_[block.end] = liveFixed;
    for (size_t j = insts.size(); j-- > 0;) {
      const size_t position = block.start + j;
      const unsigned read = recordOperands(insts[j].uses(), position);
      const unsigned written = recordOperands(insts[j].defs(), position);
      occupied_[position] = liveFixed | read | written;
      liveFixed = (liveFixed & ~written) | read;
    }
  }
}

void assignPhysicalRegisters(const std::vector<Interval *> &order,
                             const std::vector<unsigned> &occupied) {
  // Sorted positions allow an interval to query each fixed register with one
  // binary search, even in a long straight-line function with many calls.
  std::array<std::vector<size_t>, allocatable.size()> fixed;
  for (size_t pos = 0; pos < occupied.size(); ++pos) {
    for (auto reg : allocatable) {
      if (occupied[pos] & bit(reg))
        fixed[static_cast<size_t>(reg)].push_back(pos);
    }
  }

  std::array<Interval *, allocatable.size()> active{};
  for (auto *interval : order) {
    // Prefer a free register. Under pressure, keep the interval ending first
    // and spill its competitor for its whole lifetime.
    size_t furthestEnd = interval->last;
    for (auto reg : allocatable) {
      const size_t r = static_cast<size_t>(reg);
      if (interval->intersects(fixed[r]))
        continue;
      if (!active[r] || active[r]->last < interval->first) {
        interval->reg = reg;
        break;
      }
      if (active[r]->last > furthestEnd) {
        furthestEnd = active[r]->last;
        interval->reg = reg;
      }
    }
    if (interval->reg) {
      auto &prior = active[static_cast<size_t>(*interval->reg)];
      if (prior && prior->last >= interval->first)
        prior->reg.reset();
      prior = interval;
    }
  }
}

void LinearScan::assignRegisters() {
  std::vector<Interval *> order;
  order.reserve(intervals_.size());
  for (auto &interval : intervals_) {
    if (interval.first <= interval.last)
      order.push_back(&interval);
  }
  // Keep virtual register order as the tie-breaker for equal starts.
  std::stable_sort(
      order.begin(), order.end(),
      [](const Interval *a, const Interval *b) { return a->first < b->first; });
  assignPhysicalRegisters(order, occupied_);

  // Resolve spills only after all possible evictions are known.
  using SpillSlot = std::pair<size_t, int32_t>; // Last use and frame offset.
  std::priority_queue<SpillSlot, std::vector<SpillSlot>,
                      std::greater<SpillSlot>>
      spillSlots;
  for (auto *interval : order) {
    if (interval->reg) {
      for (size_t pos = interval->first; pos <= interval->last; ++pos)
        occupied_[pos] |= bit(*interval->reg);
      continue;
    }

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
bool acceptsMemory(MOpcode op, size_t operand) {
  switch (op) {
  case MOpcode::Mov:
  case MOpcode::Add:
  case MOpcode::Sub:
  case MOpcode::Xor:
  case MOpcode::Cmp:
  case MOpcode::Push:
  case MOpcode::Pop:
  case MOpcode::Neg:
    return true;
  case MOpcode::Imul:
    return operand == 1;
  case MOpcode::Shl:
  case MOpcode::Shr:
  case MOpcode::Sar:
  case MOpcode::Test:
    return operand == 0;
  default:
    return false;
  }
}

void LinearScan::foldSpill(MInst &inst) const {
  if (std::any_of(inst.operands.begin(), inst.operands.end(),
                  [](const MOperand &op) { return op.isMemory(); }))
    return;

  for (size_t i = 0; i < inst.operands.size(); ++i) {
    auto &operand = inst.operands[i];
    if (operand.kind == OperandKind::VirtualReg && acceptsMemory(inst.op, i)) {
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

MOperand LinearScan::backupSlot(PhysReg reg) {
  auto &slot = backups_[static_cast<size_t>(reg)];
  if (!slot)
    slot = function_.allocateStack(4);
  return *slot;
}

void LinearScan::rewrite(MInst inst, unsigned live, std::vector<MInst> &out) {
  rewriteRegisters(inst, [&](MReg operand) {
    if (operand.isVirtual && intervals_[operand.id].reg)
      return MReg::phys(*intervals_[operand.id].reg);
    return operand;
  });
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

void LinearScan::run() {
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
    LinearScan(function).run();
}

} // namespace sysy::backend
