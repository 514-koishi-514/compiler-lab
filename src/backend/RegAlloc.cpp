#include "RegAlloc.h"
#include "MachineIR.h"
#include <algorithm>
#include <array>
#include <functional>
#include <limits>
#include <queue>
#include <set>
#include <stdexcept>
#include <utility>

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
  std::set<size_t> def, liveIn, liveOut;
};

std::vector<BlockLiveness> computeLiveness(const MFunction &function) {
  std::vector<BlockLiveness> blocks(function.blocks.size());
  std::vector<std::vector<size_t>> predecessors(blocks.size());
  std::vector<std::pair<size_t, size_t>> work;
  size_t position = 0;
  for (size_t i = 0; i < blocks.size(); ++i) {
    auto &block = blocks[i];
    block.start = position;
    for (auto successor : function.blocks[i].successors)
      predecessors.at(successor).push_back(i);
    const auto &insts = function.blocks[i].insts;
    position += std::max<size_t>(1, insts.size());
    for (const auto &inst : insts) {
      for (auto reg : inst.uses()) {
        const auto id = number(reg);
        if (!block.def.count(id) && block.liveIn.insert(id).second)
          work.emplace_back(i, id);
      }
      for (auto reg : inst.defs())
        block.def.insert(number(reg));
    }
  }

  // Propagate each newly live register once per incoming edge. A definition
  // keeps the predecessor's live-out value from propagating to its entry.
  while (!work.empty()) {
    auto [i, id] = work.back();
    work.pop_back();
    for (auto pred : predecessors[i]) {
      auto &block = blocks[pred];
      if (block.liveOut.insert(id).second && !block.def.count(id) &&
          block.liveIn.insert(id).second)
        work.emplace_back(pred, id);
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
  void assignRegisters();
  void rewrite(MInst inst, unsigned live, std::vector<MInst> &output);
  MOperand backupSlot(PhysReg reg);

  MFunction &function_;
  std::vector<Interval> intervals_;
  // Initially describes fixed register interference. After allocation it also
  // includes assigned virtual registers, for choosing spill scratch registers.
  std::vector<unsigned> occupied_;
  std::array<std::optional<MOperand>, allocatable.size()> backups_{};
};

void LinearScan::buildIntervals() {
  auto blocks = computeLiveness(function_);
  for (size_t i = 0; i < blocks.size(); ++i) {
    const auto &block = blocks[i];
    const auto &insts = function_.blocks[i].insts;
    const size_t end = block.start + std::max<size_t>(1, insts.size()) - 1;
    occupied_.resize(end + 1);
    // The instructions below supply the interior endpoints. A live-through
    // value reaches both boundaries, including on back-edges and phi edges.
    for (auto id : block.liveIn)
      if (id >= physicalCount)
        intervals_.at(id - physicalCount).extend(block.start);

    unsigned liveFixed = 0;
    for (auto id : block.liveOut) {
      if (id >= physicalCount)
        intervals_.at(id - physicalCount).extend(end);
      else
        liveFixed |= bit(static_cast<PhysReg>(id));
    }
    occupied_[end] = liveFixed;
    for (size_t j = insts.size(); j-- > 0;) {
      const size_t position = block.start + j;
      const auto uses = insts[j].uses();
      const auto defs = insts[j].defs();
      for (const auto *regs : {&uses, &defs}) {
        for (auto reg : *regs) {
          if (reg.isVirtual)
            intervals_.at(reg.id).extend(position);
        }
      }
      const unsigned read = fixedRegisters(uses);
      const unsigned written = fixedRegisters(defs);
      occupied_[position] = liveFixed | read | written;
      liveFixed = (liveFixed & ~written) | read;
    }
  }
}

void LinearScan::assignRegisters() {
  // Sorted positions allow an interval to query each fixed register with one
  // binary search, even in a long straight-line function with many calls.
  std::array<std::vector<size_t>, allocatable.size()> fixed;
  for (size_t pos = 0; pos < occupied_.size(); ++pos) {
    for (auto reg : allocatable) {
      if (occupied_[pos] & bit(reg))
        fixed[static_cast<size_t>(reg)].push_back(pos);
    }
  }
  std::vector<Interval *> order;
  for (auto &interval : intervals_) {
    if (interval.first <= interval.last)
      order.push_back(&interval);
  }
  std::stable_sort(
      order.begin(), order.end(),
      [](const Interval *a, const Interval *b) { return a->first < b->first; });
  std::array<Interval *, allocatable.size()> active{};
  for (auto *interval : order) {
    // Prefer a free register. Under pressure, keep the interval ending first
    // and spill its competitor for its whole lifetime.
    size_t furthestEnd = interval->last;
    for (auto reg : allocatable) {
      const size_t r = static_cast<size_t>(reg);
      const auto &positions = fixed[r];
      const auto pos =
          std::lower_bound(positions.begin(), positions.end(), interval->first);
      if (pos != positions.end() && *pos <= interval->last)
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

  using SpillSlot = std::pair<size_t, int32_t>; // Last use and frame offset.
  std::priority_queue<SpillSlot, std::vector<SpillSlot>,
                      std::greater<SpillSlot>>
      spillSlots;
  for (auto *interval : order) {
    if (!interval->reg) {
      // Both endpoints are inclusive. Values used or defined by the same
      // instruction must keep distinct homes during scratch rewriting.
      if (!spillSlots.empty() && spillSlots.top().first < interval->first) {
        interval->spillOffset = spillSlots.top().second;
        spillSlots.pop();
      } else {
        interval->spillOffset = function_.allocateStack(4).value;
      }
      spillSlots.emplace(interval->last, interval->spillOffset);
      continue;
    }
    for (size_t pos = interval->first; pos <= interval->last; ++pos)
      occupied_[pos] |= bit(*interval->reg);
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

template <class F>
void rewriteRegisters(MInst &inst, F replace) {
  for (auto &operand : inst.operands) {
    if (operand.kind == OperandKind::VirtualReg) {
      operand.reg = replace(operand.reg);
      if (!operand.reg.isVirtual)
        operand.kind = OperandKind::PhysicalReg;
    } else if (operand.kind == OperandKind::Mem) {
      operand.reg = replace(operand.reg);
      if (operand.index)
        operand.index = replace(*operand.index);
    }
  }
}

MOperand LinearScan::backupSlot(PhysReg reg) {
  auto &slot = backups_[static_cast<size_t>(reg)];
  if (!slot)
    slot = function_.allocateStack(4);
  return *slot;
}

void LinearScan::rewrite(MInst inst, unsigned live, std::vector<MInst> &out) {
  rewriteRegisters(inst, [&](MReg r) {
    if (r.isVirtual && intervals_[r.id].reg)
      return MReg::phys(*intervals_[r.id].reg);
    return r;
  });

  if (std::none_of(inst.operands.begin(), inst.operands.end(),
                   [](const MOperand &op) { return op.isMemory(); })) {
    for (size_t i = 0; i < inst.operands.size(); ++i) {
      auto &operand = inst.operands[i];
      if (operand.kind == OperandKind::VirtualReg &&
          acceptsMemory(inst.op, i)) {
        operand = MOperand::stack(intervals_[operand.reg.id].spillOffset);
        break;
      }
    }
  }

  const auto uses = inst.uses();
  const auto defs = inst.defs();
  unsigned reserved = fixedRegisters(uses) | fixedRegisters(defs);
  struct Scratch {
    uint32_t id;
    PhysReg reg;
  };
  std::vector<Scratch> scratches;
  rewriteRegisters(inst, [&](MReg r) {
    if (!r.isVirtual)
      return r;
    for (auto scratch : scratches) {
      if (scratch.id == r.id)
        return MReg::phys(scratch.reg);
    }
    // Prefer a dead register. If every register is live, borrow one around
    // this instruction using a private frame slot. MOV preserves the flags.
    for (auto unavailable : {reserved | live, reserved}) {
      for (auto reg : allocatable) {
        if (unavailable & bit(reg))
          continue;
        reserved |= bit(reg);
        scratches.push_back({r.id, reg});
        auto target = MOperand::physical(reg);
        if (live & bit(reg))
          out.push_back({MOpcode::Mov, {backupSlot(reg), target}});
        if (std::find(uses.begin(), uses.end(), r) != uses.end()) {
          auto home = MOperand::stack(intervals_[r.id].spillOffset);
          out.push_back({MOpcode::Mov, {target, home}});
        }
        return MReg::phys(reg);
      }
    }
    throw std::logic_error(
        "x86 instruction requires too many simultaneous registers");
  });
  out.push_back(std::move(inst));
  for (auto scratch : scratches) {
    auto temp = MOperand::physical(scratch.reg);
    if (std::find(defs.begin(), defs.end(), MReg::virt(scratch.id)) !=
        defs.end()) {
      auto home = MOperand::stack(intervals_[scratch.id].spillOffset);
      out.push_back({MOpcode::Mov, {home, temp}});
    }
    if (live & bit(scratch.reg))
      out.push_back({MOpcode::Mov, {temp, backupSlot(scratch.reg)}});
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
