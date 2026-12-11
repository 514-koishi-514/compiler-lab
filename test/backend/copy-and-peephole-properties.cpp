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
  bool zero;
};

auto execute(const MBasicBlock &block, State state) {
  auto ref = [&](const MOperand &operand) -> uint32_t & {
    if (operand.kind == OperandKind::StackSlot)
      return state.slot;
    return operand.reg == MReg::phys(PhysReg::EAX) ? state.eax : state.ebx;
  };
  // Lowered flags are block-local. The taken edge and all data are observable.
  for (const auto &inst : block.insts) {
    const auto &ops = inst.operands;
    switch (inst.op) {
    case MOpcode::Mov:
      ref(ops[0]) = ref(ops[1]);
      break;
    case MOpcode::Add:
      ref(ops[0]) += ops[1].value;
      state.zero = ref(ops[0]) == 0;
      break;
    case MOpcode::Sub:
      ref(ops[0]) -= ops[1].value;
      state.zero = ref(ops[0]) == 0;
      break;
    case MOpcode::Shl:
      if (unsigned n = ops[1].value & 31) {
        ref(ops[0]) <<= n;
        state.zero = ref(ops[0]) == 0;
      }
      break;
    case MOpcode::SetCC:
      state.eax = (state.eax & ~255u) | state.zero;
      break;
    case MOpcode::Cmp:
      state.zero = ref(ops[0]) == ref(ops[1]);
      break;
    case MOpcode::Jcc:
      if (state.zero)
        return std::make_tuple(state.eax, state.ebx, state.slot, true);
      break;
    case MOpcode::Jmp:
      assert(ops[0].symbol == "next");
      return std::make_tuple(state.eax, state.ebx, state.slot, false);
    default:
      std::abort();
    }
  }
  return std::make_tuple(state.eax, state.ebx, state.slot, false);
}

size_t checkPeephole() {
  const auto a = MOperand::physical(PhysReg::EAX);
  const auto b = MOperand::physical(PhysReg::EBX);
  const auto s = MOperand::stack(-4);
  const auto z = MOperand::imm(0);
  const auto one = MOperand::imm(1);
  const std::vector<MInst> shapes = {{MOpcode::Mov, {a, a}},
                                     {MOpcode::Mov, {s, a}},
                                     {MOpcode::Mov, {a, s}},
                                     {MOpcode::Mov, {s, b}},
                                     {MOpcode::Mov, {b, s}},
                                     {MOpcode::Mov, {a, b}},
                                     {MOpcode::Add, {a, z}},
                                     {MOpcode::Sub, {b, z}},
                                     {MOpcode::Add, {a, one}},
                                     {MOpcode::SetCC},
                                     {MOpcode::Cmp, {a, b}},
                                     {MOpcode::Shl, {a, z}},
                                     {MOpcode::Shl, {a, MOperand::imm(32)}},
                                     {MOpcode::Shl, {a, one}}};
  std::vector<MInst> seq(5);
  size_t checked = 0;
  const size_t total = combinations(shapes.size(), seq.size());
  const MBasicBlock next{"next"};
  for (size_t code = 0; code < total; ++code) {
    size_t digits = code;
    for (auto &inst : seq) {
      inst = shapes[digits % shapes.size()];
      digits /= shapes.size();
    }
    for (bool branch : {false, true}) {
      MBasicBlock before{"block", seq};
      if (branch)
        before.insts.push_back(
            {MOpcode::Jcc, {MOperand::label("else")}, Cond::E});
      before.insts.push_back({MOpcode::Jmp, {MOperand::label("next")}});
      auto after = before;
      simplify(after, &next);
      for (State seed : {State{0, 1, 7, true}, State{~0u, 0, 45, false},
                         State{12, 12, 0, true}, State{128, 255, 255, false}}) {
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
  std::cout << checkPeephole() << " peephole state/branch comparisons\n";
}
