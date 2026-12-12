/* Build and run from the repository root with GCC or Clang:
   c++ -std=c++17 -O2 -fno-access-control -Isrc/backend \
     test/backend/regalloc-properties.cpp src/backend/MachineIR.cpp \
     -o /tmp/regalloc-properties && /tmp/regalloc-properties
*/
// Access control is disabled for this test translation unit so production
// code needs no test hooks. Do not additionally link RegAlloc.cpp.
#include <cassert>
#include <iostream>
#include <map>
#include <random>
#include "RegAlloc.cpp"

using namespace sysy::backend;
using Op = MOpcode;
using R = PhysReg;

using Bounds = std::pair<int, int>;
void checkHomes(const std::vector<Bounds> &bounds,
                const std::vector<unsigned> &fixed) {
  MFunction f{"f"};
  f.vregCount = bounds.size();
  IntervalAllocator a(f);
  for (size_t i = 0; i < bounds.size(); ++i) {
    a.intervals_[i].addRange(2 * bounds[i].first, 2 * bounds[i].second + 1);
  }
  a.occupied_ = fixed;
  a.assignRegisters();
  std::vector<unsigned> regs = fixed;
  std::vector<std::set<int>> slots(fixed.size());
  for (const auto &v : a.intervals_) {
    if (!v.reg)
      assert(v.spillOffset < 0 && v.spillOffset >= -f.frameSize &&
             v.spillOffset % 4 == 0);
    for (size_t p = v.first; p <= v.last; ++p) {
      if (v.reg) {
        unsigned mask = 1u << static_cast<unsigned>(*v.reg);
        assert(!(regs[p] & mask)); // Prior interval or fixed interference.
        regs[p] |= mask;
      } else {
        assert(slots[p].insert(v.spillOffset).second);
      }
    }
  }
  assert(a.occupied_ == regs);
}

void intervals() {
  std::vector<Bounds> range;
  for (int i = 0; i < 3; ++i)
    for (int j = i; j < 3; ++j)
      range.emplace_back(i, j);
  size_t cases = 0;
  for (unsigned r = 0; r < 6; ++r) {
    for (unsigned s = r + 1; s < 6; ++s) {
      for (int pattern = 0; pattern < 64; ++pattern) {
        std::vector<unsigned> fixed(3, 63 ^ (1u << r) ^ (1u << s));
        for (int i = 0; i < 3; ++i)
          fixed[i] |= ((pattern >> (2 * i) & 1u) << r) |
                      ((pattern >> (2 * i + 1) & 1u) << s);
        for (auto a : range)
          for (auto b : range)
            for (auto c : range)
              for (auto d : range) {
                checkHomes({a, b, c, d}, fixed);
                ++cases;
              }
      }
    }
  }
  // Larger, deterministic samples include all six simultaneous homes,
  // nested ranges, disjoint fixed positions and many reused spill slots.
  std::mt19937 rng(0x53595359);
  for (int i = 0; i < 20000; ++i) {
    std::vector<unsigned> fixed(4 + rng() % 37);
    for (auto &p : fixed)
      p = rng() % 3 ? 0u : rng() & 63u;
    std::vector<Bounds> v(1 + rng() % 52);
    for (auto &[x, y] : v) {
      x = rng() % fixed.size();
      y = rng() % fixed.size();
      if (x > y)
        std::swap(x, y);
    }
    checkHomes(v, fixed);
    ++cases;
  }
  std::cout << "Interval/fixed-register/spill-slot assignments: " << cases
            << '\n';
}

void liveness() {
  const auto v = MOperand::virt(0);
  const auto eax = MOperand::physical(R::EAX);
  const MInst read{Op::Cmp, {v, eax}}, writeV{Op::Mov, {v, MOperand::imm(4)}},
      writeE{Op::Mov, {eax, MOperand::imm(5)}};
  // Independent, two-bit read/write masks along with each block template.
  struct Step {
    MInst inst;
    unsigned read, written;
  };
  const Step r{read, 3, 0}, w{writeV, 0, 1}, e{writeE, 0, 2};
  const std::vector<std::vector<Step>> shapes{{},        {r},       {w, e},
                                              {r, w, e}, {w, e, r}, {w, r, e}};
  size_t cases = 0;
  for (int graph = 0; graph < 512; ++graph)
    for (const auto &x : shapes)
      for (const auto &y : shapes)
        for (const auto &z : shapes) {
          MFunction f{"f"};
          f.vregCount = 1;
          size_t starts[3], count = 0;
          const std::array<const std::vector<Step> *, 3> seq{&x, &y, &z};
          unsigned ins[3]{}, outs[3]{};
          for (int i = 0; i < 3; ++i) {
            f.blocks.push_back({"b"});
            starts[i] = count;
            count += std::max<size_t>(1, seq[i]->size());
            for (const auto &s : *seq[i])
              f.blocks[i].insts.push_back(s.inst);
            for (int j = 0; j < 3; ++j)
              if (graph & (1 << (3 * i + j)))
                f.blocks[i].successors.push_back(j);
          }
          // Dense backwards fixed point, independently of the production
          // predecessor worklist and MachineIR's use/def implementation.
          bool change;
          do {
            change = false;
            for (int i = 0; i < 3; ++i) {
              unsigned state = 0;
              for (int j = 0; j < 3; ++j)
                if (graph & (1 << (3 * i + j)))
                  state |= ins[j];
              outs[i] = state;
              for (auto s = seq[i]->rbegin(); s != seq[i]->rend(); ++s)
                state = (state & ~s->written) | s->read;
              change |= ins[i] != state;
              ins[i] = state;
            }
          } while (change);
          const auto blocks = computeLiveness(f);
          IntervalAllocator a(f);
          a.buildIntervals();
          std::vector<unsigned> occupied(count, 0);
          std::vector<bool> expected(2 * count), actual(2 * count);
          size_t first = SIZE_MAX, last = 0;
          for (int i = 0; i < 3; ++i) {
            const auto &b = blocks[i];
            assert(b.start == starts[i]);
            assert(bool(b.liveIn.count(physicalCount)) == bool(ins[i] & 1));
            assert(bool(b.liveOut.count(physicalCount)) == bool(outs[i] & 1));
            assert(bool(b.liveIn.count(0)) == bool(ins[i] & 2));
            assert(bool(b.liveOut.count(0)) == bool(outs[i] & 2));
            unsigned state = outs[i];
            for (size_t k = std::max<size_t>(1, seq[i]->size()); k-- > 0;) {
              unsigned rMask = 0, wMask = 0;
              if (!seq[i]->empty()) {
                rMask = seq[i]->at(k).read;
                wMask = seq[i]->at(k).written;
              }
              size_t p = starts[i] + k;
              unsigned busy = state | rMask | wMask;
              if (busy & 1) {
                first = std::min(first, p);
                last = std::max(last, p);
              }
              if (busy & 2)
                occupied[p] = 1;
              expected[2 * p + 1] = (state | wMask) & 1;
              state = (state & ~wMask) | rMask;
              expected[2 * p] = state & 1;
            }
          }
          for (auto [begin, end] : a.intervals_[0].ranges) {
            assert(begin <= end);
            for (size_t pos = begin; pos <= end; ++pos) {
              assert(!actual.at(pos));
              actual[pos] = true;
            }
          }
          assert(actual == expected);
          assert(a.occupied_ == occupied && a.intervals_[0].first == first &&
                 a.intervals_[0].last == last);
          ++cases;
        }
  std::cout << "Three-block CFG liveness assignments: " << cases << '\n';
}

void allocationPolicy() {
  // Latches 3 and 4 share an inner header. The outer loop exits to 6.
  MFunction f{"nested"};
  for (auto succ : std::vector<std::vector<size_t>>{
           {1}, {2, 6}, {3, 5}, {2, 4}, {2}, {1}, {}})
    f.blocks.push_back({"b", {}, succ});
  const std::vector<unsigned> weights{1, 10, 100, 100, 100, 10, 1};
  assert(loopWeights(computeLiveness(f)) == weights);

  // Only one free register. A loop-carried value and its increment can
  // share it across the two copies. The cold parameter stays at EBP+8.
  const auto arg = f.newVReg(), counter = f.newVReg(), inc = f.newVReg();
  const auto home = MOperand::stack(8), one = MOperand::imm(1);
  f.blocks[0].insts = {{Op::Mov, {arg, home}}, {Op::Mov, {counter, one}}};
  f.blocks[3].insts = {{Op::Mov, {inc, counter}},
                       {Op::Add, {inc, one}},
                       {Op::Mov, {counter, inc}}};
  f.blocks[6].insts = {{Op::Cmp, {arg, counter}}};
  for (bool redefined : {false, true}) {
    if (redefined)
      f.blocks[0].insts.push_back({Op::Add, {arg, one}});
    IntervalAllocator a(f);
    a.buildIntervals();
    for (auto &mask : a.occupied_)
      mask |= 62;
    a.assignRegisters();
    const auto &v = a.intervals_;
    assert(v[1].reg == R::EAX && v[2].reg == R::EAX);
    assert(!v[0].reg && v[0].spillOffset == (redefined ? -4 : 8));
    std::vector<MInst> out;
    a.rewrite(f.blocks[0].insts[0], 0, out);
    assert(out.empty() == !redefined);
  }
}

using Word = uint32_t;
struct State {
  std::array<Word, 8> physical{};
  std::array<Word, 3> virt{};
  std::map<Word, Word> memory;
  Word flags = 0;
  unsigned reads = 0, writes = 0;
  Word readReg(MReg r) {
    reads |= 1u << number(r);
    return r.isVirtual ? virt.at(r.id) : physical.at(r.id);
  }
  void writeReg(MReg r, Word value) {
    writes |= 1u << number(r);
    (r.isVirtual ? virt.at(r.id) : physical.at(r.id)) = value;
  }
  Word readPhys(R r) { return readReg(MReg::phys(r)); }
  void writePhys(R r, Word value) { writeReg(MReg::phys(r), value); }
  Word addr(const MOperand &a) {
    if (a.kind == OperandKind::GlobalMem || a.kind == OperandKind::GlobalAddr)
      return 0x12340000u + Word(a.value) +
             (a.index ? readReg(*a.index) * a.scale : 0);
    if (a.kind == OperandKind::StackSlot)
      return readPhys(R::EBP) + Word(a.value);
    assert(a.kind == OperandKind::Mem);
    return readReg(a.reg) + (a.index ? readReg(*a.index) * a.scale : 0) +
           Word(a.value);
  }
  Word load(Word addr) const {
    auto it = memory.find(addr);
    return it == memory.end() ? addr * 997 + 123 : it->second;
  }
  Word read(const MOperand &a) {
    if (a.isReg())
      return readReg(a.reg);
    if (a.kind == OperandKind::Imm32)
      return a.value;
    if (a.kind == OperandKind::GlobalAddr)
      return addr(a);
    return load(addr(a));
  }
  void write(const MOperand &a, Word x) {
    if (a.isReg())
      writeReg(a.reg, x);
    else
      memory[addr(a)] = x;
  }
  // Only equality/inequality of flags before and after the rewrite matters.
  // Fingerprints also expose a helper that overwrites flags.
  void setFlags(Word x, Word y, Op op) {
    flags = ((x * 2654435761u) ^ (y * 211u)) + static_cast<unsigned>(op);
  }
  void execute(const MInst &i) {
    const auto &o = i.operands;
    switch (i.op) {
    case Op::Mov:
      write(o[0], read(o[1]));
      return;
    case Op::Lea:
      write(o[0], addr(o[1]));
      return;
    case Op::Movzx:
      write(o[0], readPhys(R::EAX) & 255);
      return;
    case Op::Cmov: {
      Word old = read(o[0]), source = read(o[1]);
      write(o[0], flags & 1 ? source : old);
      return;
    }
    case Op::SetCC:
      // Only AL flows from SetCC to Movzx. Upper EAX bits are dead in
      // this instruction pair, so they require no allocator input.
      writePhys(R::EAX, (physical[0] & ~255u) | (flags & 1));
      return;
    case Op::Push: {
      Word x = read(o[0]);
      Word sp = readPhys(R::ESP) - 4;
      writePhys(R::ESP, sp);
      memory[sp] = x;
      return;
    }
    case Op::Pop: {
      Word sp = readPhys(R::ESP);
      Word x = load(sp);
      writePhys(R::ESP, sp + 4);
      write(o[0], x);
      return;
    }
    case Op::Cdq:
      writePhys(R::EDX, 0u - (readPhys(R::EAX) >> 31));
      return;
    case Op::Imul:
      if (o.size() == 1) {
        const auto x = readPhys(R::EAX), y = read(o[0]);
        const uint64_t product = int64_t(int32_t(x)) * int32_t(y);
        writePhys(R::EAX, Word(product));
        writePhys(R::EDX, Word(product >> 32));
        setFlags(x, y, i.op);
        return;
      }
      break;
    case Op::Idiv: {
      const auto high = int32_t(readPhys(R::EDX));
      const auto n = int64_t(high) * 4294967296ll + readPhys(R::EAX);
      const int d = int32_t(read(o[0]));
      assert(d && n / d >= INT32_MIN && n / d <= INT32_MAX);
      writePhys(R::EAX, Word(n / d));
      writePhys(R::EDX, Word(n % d));
      return;
    }
    case Op::Call:
      readPhys(R::ESP);
      writePhys(R::EAX, 0xaabc);
      writePhys(R::ECX, 0x1112);
      writePhys(R::EDX, 0x5678);
      flags = 12345;
      return;
    case Op::Ret:
      if (i.returnsValue)
        readPhys(R::EAX);
      writePhys(R::ESP, readPhys(R::ESP) + 4);
      return;
    case Op::Jcc:
    case Op::Jmp:
    case Op::Comment:
      return;
    default:
      break;
    }
    Word x = read(o[i.op == Op::Imul && o.size() == 3 ? 1 : 0]);
    Word y = o.size() == 1 ? 0 : read(o.back());
    Word t = 0;
    switch (i.op) {
    case Op::Add:
      t = x + y;
      break;
    case Op::Sub:
      t = x - y;
      break;
    case Op::Imul:
      t = x * y;
      break;
    case Op::Neg:
      t = 0u - x;
      break;
    case Op::And:
      t = x & y;
      break;
    case Op::Xor:
      t = x ^ y;
      break;
    case Op::Shl:
      t = x << (y & 31);
      break;
    case Op::Shr:
      t = x >> (y & 31);
      break;
    case Op::Sar:
      t = Word(int32_t(x) >> (y & 31));
      break;
    case Op::Cmp:
    case Op::Test:
      setFlags(x, y, i.op);
      return;
    default:
      std::abort();
    }
    write(o[0], t);
    if ((i.op != Op::Shl && i.op != Op::Shr && i.op != Op::Sar) || (y & 31))
      setFlags(x, y, i.op);
  }
  void run(const MInst &inst) {
    reads = writes = 0;
    execute(inst);
    auto mask = [](const std::vector<MReg> &regs) {
      unsigned result = 0;
      for (auto r : regs)
        result |= 1u << number(r);
      return result;
    };
    assert(reads == mask(inst.uses()));
    assert(writes == mask(inst.defs()));
  }
};

void checkRewrite(const MInst &inst, const std::vector<unsigned> &homes,
                  unsigned live, unsigned seed, size_t &borrowed) {
  MFunction f{"f"};
  f.vregCount = homes.size();
  f.allocateStack(32);
  IntervalAllocator a(f);
  State ref;
  ref.flags = seed;
  for (int i = 0; i < 8; ++i)
    ref.physical[i] = 0x0a902840u + 4 * i;
  ref.physical[0] = 0x83000005; // EDX:EAX is a sign-extended negative dividend.
  ref.physical[1] = 13;
  ref.physical[2] = ~0u;
  ref.physical[6] = 0x70000000;
  ref.physical[7] = 0x60000000;
  State actual = ref;
  for (size_t i = 0; i < homes.size(); ++i) {
    Word value = (seed ? 0x80400141u : 0x00010381u) + 17 * i;
    ref.virt[i] = value;
    if (homes[i] < 6) {
      a.intervals_[i].reg = static_cast<R>(homes[i]);
      ref.physical[homes[i]] = actual.physical[homes[i]] = value;
      live |= 1u << homes[i];
    } else {
      auto home = f.allocateStack(4);
      a.intervals_[i].spillOffset = home.value;
      actual.write(home, value);
    }
  }
  int frameBeforeRewrite = f.frameSize;
  std::vector<MInst> output;
  a.rewrite(inst, live, output);
  borrowed += f.frameSize != frameBeforeRewrite;
  ref.run(inst);
  for (const auto &op : output) {
    for (const auto &o : op.operands) {
      assert(!o.reg.isVirtual && (!o.index || !o.index->isVirtual));
    }
    assert(std::count_if(op.operands.begin(), op.operands.end(),
                         [](const MOperand &o) { return o.isMemory(); }) <= 1);
    actual.run(op);
  }
  assert(actual.flags == ref.flags);
  auto wanted = ref.physical;
  for (size_t i = 0; i < homes.size(); ++i) {
    if (homes[i] < 6)
      wanted[homes[i]] = ref.virt[i];
    else
      assert(actual.read(MOperand::stack(a.intervals_[i].spillOffset)) ==
             ref.virt[i]);
  }
  // Every original physical definition must produce its architectural result
  // even when its output dies at this instruction. Extra live registers model
  // unrelated values that the rewrite may have to borrow and restore.
  unsigned checkMask = live | fixedRegisters(inst.defs()) | (3u << 6);
  for (size_t i = 0; i < 8; ++i)
    if (checkMask & (1u << i))
      assert(actual.physical[i] == wanted[i]);
  for (auto [address, value] : ref.memory)
    assert(actual.load(address) == value);
  for (auto [address, value] : actual.memory) {
    if (address >= ref.physical[6] - f.frameSize &&
        address < ref.physical[6] - 32)
      continue; // Scratch backups and spill slots are private.
    assert(ref.load(address) == value);
  }
}

void rewrites() {
  const auto a = MOperand::virt(0), b = MOperand::virt(1),
             c = MOperand::virt(2), local = MOperand::stack(-8),
             imm = MOperand::imm(INT32_MIN), glob = MOperand::globalMem("g"),
             addr = MOperand::globalAddr("g"), eax = MOperand::physical(R::EAX),
             ecx = MOperand::physical(R::ECX);
  const auto indexedGlobal = MOperand::globalMem("g", -20, b.reg, 8);
  std::vector<MInst> insts;
  for (Op op : {Op::Mov, Op::Add, Op::Sub, Op::Imul, Op::Cmp, Op::Test, Op::And,
                Op::Xor}) {
    insts.push_back({op, {a, a}});
    insts.push_back({op, {a, b}});
    insts.push_back({op, {a, eax}});
    insts.push_back({op, {a, imm}});
    if (op != Op::Test)
      insts.push_back({op, {a, local}});
    insts.push_back({op, {eax, a}});
  }
  for (const auto &m :
       {MOperand::mem(a.reg), MOperand::mem(b.reg, -2047),
        MOperand::mem(b.reg, 31, c.reg, 4), MOperand::mem(a.reg, -31, b.reg, 2),
        MOperand::mem(a.reg, 0, a.reg, 4), local, glob, indexedGlobal}) {
    insts.push_back({Op::Mov, {a, m}});
    insts.push_back({Op::Mov, {m, a}});
    insts.push_back({Op::Lea, {a, m}});
    insts.push_back({Op::Mov, {m, imm}});
    insts.push_back({Op::Mov, {m, eax}});
    insts.push_back({Op::Mov, {eax, m}});
    insts.push_back({Op::Push, {m}});
    insts.push_back({Op::Imul, {m}});
    insts.push_back({Op::Cmov, {a, m}});
    insts.push_back({Op::Imul, {a, m, MOperand::imm(77)}});
  }
  for (Op op : {Op::Shl, Op::Shr, Op::Sar})
    for (int count : {0, 1, 8, 31})
      insts.push_back({op, {a, MOperand::imm(count)}});
  for (Op op : {Op::Neg, Op::Push, Op::Pop, Op::Movzx})
    insts.push_back({op, {a}});
  insts.push_back({Op::Mov, {a, addr}});
  insts.push_back({Op::Cmov, {a, b}});
  insts.push_back({Op::Cmov, {a, a}});
  insts.push_back({Op::Imul, {a}});
  insts.push_back({Op::Imul, {a, b, imm}});
  insts.push_back({Op::Imul, {a, a, imm}});
  insts.push_back({Op::Cdq});
  insts.push_back({Op::SetCC});
  insts.push_back({Op::Idiv, {ecx}});
  insts.push_back({Op::Call, {MOperand::label("fn")}});
  insts.push_back({Op::Ret, {}, Cond::E, true});
  insts.push_back({Op::Ret});
  size_t cases = 0, borrowed = 0;
  for (const auto &inst : insts) {
    unsigned count = 0;
    auto add = [&](MReg r) {
      if (r.isVirtual)
        count = std::max(count, r.id + 1);
    };
    for (const auto &o : inst.operands) {
      add(o.reg);
      if (o.index)
        add(*o.index);
    }
    auto fixed = fixedRegisters(inst.uses()) | fixedRegisters(inst.defs());
    std::vector<unsigned> homes(count);
    auto enumerate = [&](auto rec, unsigned i, unsigned used) -> void {
      if (i < count) {
        for (unsigned h = 0; h <= 6; ++h)
          if (h == 6 || !((used | fixed) & (1u << h))) {
            homes[i] = h;
            rec(rec, i + 1, used | (1u << h));
          }
        return;
      }
      for (unsigned mask = 0; mask < 64; ++mask) {
        if (mask & (used | fixed))
          continue; // Enumerate each effective occupancy once.
        for (unsigned seed : {0u, 1u}) {
          checkRewrite(inst, homes, mask | fixed, seed, borrowed);
          ++cases;
        }
      }
    };
    enumerate(enumerate, 0, 0);
  }
  std::cout << "Single-instruction spill rewrites: " << cases << " ("
            << borrowed << " borrowed occupied registers)\n";
}

#ifdef NDEBUG
#error Checks require assertions.
#endif

int main() {
  intervals();
  liveness();
  allocationPolicy();
  rewrites();
}
