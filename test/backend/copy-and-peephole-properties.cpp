/* Build and run from the repository root:
   c++ -std=c++17 -O2 -Isrc test/backend/copy-and-peephole-properties.cpp \
     src/backend/MachineIR.cpp src/ir/[A-Z]*.cpp -o /tmp/check-lowering && \
     /tmp/check-lowering
*/
#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <iostream>
#include <numeric>
#include <tuple>
#include "backend/CodeGen.cpp"
#include "backend/Peephole.cpp"

#ifdef NDEBUG
#error Checks require assertions.
#endif

using namespace sysy::backend;

namespace {
size_t combinations(size_t choices, size_t length) {
  size_t count = 1;
  while (length--)
    count *= choices;
  return count;
}

size_t checkCopies() {
  size_t checked = 0;
  for (unsigned count = 1; count <= 7; ++count) {
    // Every destination, one outside register and one immediate are sources.
    const unsigned choices = count + 2;
    const size_t total = combinations(choices, count);
    for (size_t code = 0; code < total; ++code) {
      MFunction function{"f"};
      MBasicBlock edge{"edge"};
      function.vregCount = count + 1;
      std::vector<Copy> copies;
      std::vector<unsigned> expected(count), regs(count + 1);
      std::iota(regs.begin(), regs.end(), 0u);
      size_t digits = code;
      for (unsigned dst = 0; dst < count; ++dst) {
        unsigned src = digits % choices;
        digits /= choices;
        expected[dst] = src;
        if (src != dst)
          copies.push_back({MOperand::virt(dst), src == count + 1
                                                     ? MOperand::imm(src)
                                                     : MOperand::virt(src)});
      }
      emitCopies(function, edge, std::move(copies));
      regs.resize(function.vregCount);
      for (const auto &inst : edge.insts) {
        assert(inst.op == MOpcode::Mov);
        const auto &src = inst.operands.at(1);
        regs.at(inst.operands.at(0).reg.id) =
            src.isReg() ? regs.at(src.reg.id) : src.value;
      }
      assert(std::equal(expected.begin(), expected.end(), regs.begin()));
      ++checked;
    }
  }
  return checked;
}

struct State {
  uint32_t eax, ebx, slot;
  bool zero, less; // ZF and SF xor OF.
};

bool taken(Cond cond, const State &state) {
  switch (cond) {
  case Cond::E:
    return state.zero;
  case Cond::NE:
    return !state.zero;
  case Cond::L:
    return state.less;
  case Cond::LE:
    return state.less || state.zero;
  case Cond::G:
    return !state.less && !state.zero;
  case Cond::GE:
    return !state.less;
  }
  std::abort();
}

auto execute(const MBasicBlock &block, State state, bool fallsToElse = false) {
  auto ref = [&](const MOperand &operand) -> uint32_t & {
    if (operand.kind == OperandKind::StackSlot)
      return state.slot;
    return operand.reg == MReg::phys(PhysReg::EAX) ? state.eax : state.ebx;
  };
  auto value = [&](const MOperand &op) -> int64_t {
    return sysy::ir::signedI32(ref(op));
  };
  auto flags = [&](int64_t result) {
    state.zero = static_cast<uint32_t>(result) == 0;
    state.less = result < 0;
    return static_cast<uint32_t>(result);
  };
  // Lowered flags are block-local. The taken edge and all data are observable.
  for (const auto &inst : block.insts) {
    const auto &ops = inst.operands;
    switch (inst.op) {
    case MOpcode::Mov:
      ref(ops[0]) = ref(ops[1]);
      break;
    case MOpcode::Cmov:
      if (taken(inst.cond, state))
        ref(ops[0]) = ref(ops[1]);
      break;
    case MOpcode::And:
      ref(ops[0]) = flags(sysy::ir::signedI32(ref(ops[0]) & ref(ops[1])));
      break;
    case MOpcode::Add:
      ref(ops[0]) = flags(value(ops[0]) + ops[1].value);
      break;
    case MOpcode::Sub:
      ref(ops[0]) = flags(value(ops[0]) - ops[1].value);
      break;
    case MOpcode::Shl:
      if (unsigned n = ops[1].value & 31) {
        assert(n == 1); // OF is defined only for a one-bit shift.
        ref(ops[0]) = flags(value(ops[0]) * 2);
      }
      break;
    case MOpcode::SetCC:
      state.eax = (state.eax & ~255u) | taken(inst.cond, state);
      break;
    case MOpcode::Cmp:
      flags(value(ops[0]) - value(ops[1]));
      break;
    case MOpcode::Test:
      flags(sysy::ir::signedI32(ref(ops[0]) & ref(ops[1])));
      break;
    case MOpcode::Jcc:
      if (!taken(inst.cond, state))
        break;
      [[fallthrough]];
    case MOpcode::Jmp:
      assert(ops[0].symbol == "next" || ops[0].symbol == "else");
      return std::make_tuple(state.eax, state.ebx, state.slot,
                             ops[0].symbol == "else");
    default:
      std::abort();
    }
  }
  return std::make_tuple(state.eax, state.ebx, state.slot, fallsToElse);
}

size_t checkBackEdges() {
  const auto a = MOperand::physical(PhysReg::EAX);
  const auto b = MOperand::physical(PhysReg::EBX);
  const auto body = MOperand::label("else");
  const auto exit = MOperand::label("next");
  const auto header = MOperand::label("header");
  const std::vector<MBasicBlock> loop = {
      {"header",
       {{MOpcode::Cmp, {a, b}}, {MOpcode::Jcc, {body}}, {MOpcode::Jmp, {exit}}},
       {1, 2}},
      {"else",
       {{MOpcode::Add, {a, MOperand::imm(1)}}, {MOpcode::Jmp, {header}}},
       {0}},
      {"next", {{MOpcode::Ret}}}};

  size_t checked = 0;
  for (auto op : {MOpcode::Cmp, MOpcode::Test}) {
    for (auto cond :
         {Cond::E, Cond::NE, Cond::L, Cond::LE, Cond::G, Cond::GE}) {
      MModule module;
      module.functions.push_back({"f", loop});
      auto &blocks = module.functions.front().blocks;
      blocks[0].insts[0].op = op;
      blocks[0].insts[1].cond = cond;
      const auto original = blocks[0];
      Peephole::run(module);
      assert(blocks[0].insts.size() == 2 && blocks[1].insts.size() == 3);
      assert(blocks[1].insts.back().op == MOpcode::Jcc);
      assert(blocks[1].successors == original.successors);
      for (State seed :
           {State{0, 1, 7, true, false}, State{~0u, ~0u, 0, false, true},
            State{2, 1, 0, true, false},
            State{0x7fffffffu, 0x80000000u, 42, false, false}}) {
        // The initial guard and the test after the increment must both
        // choose the same edge as a visit to the original header.
        assert(execute(blocks[0], seed, true) == execute(original, seed));
        auto incremented = seed;
        ++incremented.eax;
        assert(execute(blocks[1], seed) == execute(original, incremented));
        checked += 2;
      }
    }
  }

  auto reject = [&](auto modify) {
    auto blocks = loop;
    modify(blocks);
    const auto latch = blocks[1];
    foldBackEdges(blocks);
    assert(blocks[1].successors == latch.successors);
    assert(blocks[1].insts.size() == latch.insts.size());
    assert(blocks[1].insts.back().operands[0] == header);
  };
  reject([&](auto &blocks) {
    auto &test = blocks[0].insts;
    test.insert(test.begin(), MInst{MOpcode::Mov, {a, b}});
  });
  reject([](auto &blocks) { blocks[0].insts[0].op = MOpcode::Add; });
  reject([&](auto &blocks) {
    blocks[0].successors = {2, 1}; // The false edge is not a fallthrough.
    blocks[0].insts[1].operands[0] = exit;
    blocks[0].insts[2].operands[0] = body;
  });
  reject([&](auto &blocks) {
    blocks[1].successors = {2, 0};
    auto &insts = blocks[1].insts;
    insts.insert(insts.end() - 1, MInst{MOpcode::Jcc, {exit}});
  });
  return checked;
}

size_t checkPeephole() {
  const auto a = MOperand::physical(PhysReg::EAX);
  const auto b = MOperand::physical(PhysReg::EBX);
  const auto s = MOperand::stack(-4);
  const auto z = MOperand::imm(0);
  const auto one = MOperand::imm(1);
  const std::vector<MInst> shapes = {
      {MOpcode::Mov, {a, a}},   {MOpcode::Mov, {s, a}},
      {MOpcode::Mov, {a, s}},   {MOpcode::Mov, {s, b}},
      {MOpcode::Mov, {b, s}},   {MOpcode::Mov, {a, b}},
      {MOpcode::Mov, {b, a}},   {MOpcode::Add, {a, z}},
      {MOpcode::Sub, {b, z}},   {MOpcode::Add, {a, one}},
      {MOpcode::SetCC},         {MOpcode::Cmp, {a, b}},
      {MOpcode::Shl, {a, z}},   {MOpcode::Shl, {a, MOperand::imm(32)}},
      {MOpcode::Shl, {a, one}}, {MOpcode::Cmov, {a, b}, Cond::GE},
      {MOpcode::And, {a, b}}};
  std::vector<MInst> seq(5);
  size_t checked = 0;
  const size_t total = combinations(shapes.size(), seq.size());
  const MBasicBlock next{"next"};
  const auto fallthrough = MOperand::label("next");
  const auto other = MOperand::label("else");
  std::vector<MBasicBlock> endings = {
      {"block", {{MOpcode::Jmp, {fallthrough}}}, {1}}};
  for (auto cond : {Cond::E, Cond::NE, Cond::L, Cond::LE, Cond::G, Cond::GE}) {
    endings.push_back(
        {"block",
         {{MOpcode::Jcc, {other}, cond}, {MOpcode::Jmp, {fallthrough}}},
         {2, 1}});
    endings.push_back(
        {"block",
         {{MOpcode::Jcc, {fallthrough}, cond}, {MOpcode::Jmp, {other}}},
         {1, 2}});
  }
  for (size_t code = 0; code < total; ++code) {
    size_t digits = code;
    for (auto &inst : seq) {
      inst = shapes[digits % shapes.size()];
      digits /= shapes.size();
    }
    for (const auto &ending : endings) {
      MBasicBlock before{"block", seq, ending.successors};
      before.insts.insert(before.insts.end(), ending.insts.begin(),
                          ending.insts.end());
      auto after = before;
      simplify(after, &next);
      if (ending.successors.size() == 2) {
        assert(after.insts.back().op == MOpcode::Jcc);
        assert(after.insts.back().operands[0] == other);
        assert(after.successors[0] == 2 && after.successors[1] == 1);
      }
      for (State seed :
           {State{0, 1, 7, true, false}, State{~0u, 0, 45, false, true},
            State{12, 12, 0, false, false},
            State{0x7fffffffu, 0x80000000u, 255, false, true}}) {
        assert(execute(before, seed) == execute(after, seed));
        ++checked;
      }
    }
  }
  return checked;
}
} // namespace

int main() {
  std::cout << checkCopies() << " simultaneous-copy maps\n";
  std::cout << checkBackEdges() << " loop guard and latch comparisons\n";
  std::cout << checkPeephole() << " peephole state/branch comparisons\n";
}
