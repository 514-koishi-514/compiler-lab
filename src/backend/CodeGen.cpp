#include "CodeGen.h"
#include "ir/Module.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sysy::backend {
namespace {

// Only the entry point and external runtime symbols need cdecl decoration.
std::string functionSymbol(const ir::Function &function) {
  if (function.isDeclaration() || function.getName() == "main")
    return "_" + function.getName();
  return function.getName();
}

struct FunctionInfo {
  std::vector<const ir::Function *> callees;
  std::vector<const ir::AllocaInst *> staticCandidates;
};
using CallGraph = std::unordered_map<const ir::Function *, FunctionInfo>;
using StaticArrays = std::unordered_map<const ir::AllocaInst *, std::string>;

FunctionInfo analyzeFunction(const ir::Function &function) {
  FunctionInfo info;
  // All entry-block arrays share a strict 64 KiB stack budget. An array
  // moved to BSS leaves the remaining space available to smaller arrays.
  size_t remainingBytes = 64 * 1024;
  for (const auto &block : function.getBlocks()) {
    for (const auto &inst : block->getInstructions()) {
      if (const auto *call = dynamic_cast<const ir::CallInst *>(inst.get())) {
        if (!call->getCallee()->isDeclaration())
          info.callees.push_back(call->getCallee());
        continue;
      }

      const auto *alloc = dynamic_cast<const ir::AllocaInst *>(inst.get());
      if (!alloc || !alloc->getAllocatedType()->isArray())
        continue;
      const size_t bytes = alloc->getAllocatedType()->sizeInBytes();
      if (bytes >= remainingBytes)
        info.staticCandidates.push_back(alloc);
      else
        remainingBytes -= bytes;
    }
  }
  return info;
}

bool isRecursive(const ir::Function *function, const CallGraph &graph) {
  auto pending = graph.at(function).callees;
  std::unordered_set<const ir::Function *> visited;
  while (!pending.empty()) {
    const auto *callee = pending.back();
    pending.pop_back();
    if (callee == function)
      return true;
    if (visited.insert(callee).second) {
      const auto &next = graph.at(callee).callees;
      pending.insert(pending.end(), next.begin(), next.end());
    }
  }
  return false;
}

StaticArrays allocateStaticArrays(const ir::Module &module, MModule &result) {
  CallGraph graph;
  for (const auto &function : module.getFunctions()) {
    if (!function->isDeclaration())
      graph.emplace(function.get(), analyzeFunction(*function));
  }

  StaticArrays symbols;
  for (const auto &function : module.getFunctions()) {
    if (function->isDeclaration())
      continue;
    const auto &arrays = graph.at(function.get()).staticCandidates;
    if (arrays.empty() || isRecursive(function.get(), graph))
      continue;
    // Only non-recursive functions have at most one live activation. Their
    // initializers still execute each time the declaration is reached.
    for (const auto *alloc : arrays) {
      const auto name = "s_" + std::to_string(symbols.size());
      const auto bytes = alloc->getAllocatedType()->sizeInBytes();
      result.globals.push_back({name, (bytes + 3) / 4});
      symbols.emplace(alloc, name);
    }
  }
  return symbols;
}

void flattenInitializer(const ir::Constant &value,
                        std::vector<int32_t> &words) {
  // Keep one cursor per array dimension, even for very wide initializers.
  std::vector<std::pair<const ir::ConstantArray *, size_t>> stack;
  auto append = [&](const ir::Constant *element) {
    if (const auto *integer = dynamic_cast<const ir::ConstantInt *>(element))
      words.push_back(integer->getValue());
    else if (const auto *array =
                 dynamic_cast<const ir::ConstantArray *>(element))
      stack.emplace_back(array, 0);
    else
      words.insert(words.end(), element->getType()->sizeInBytes() / 4, 0);
  };
  append(&value);
  while (!stack.empty()) {
    auto &[array, next] = stack.back();
    if (next == array->getNumElements())
      stack.pop_back();
    else
      append(array->getElement(next++));
  }
}

// Returns a nonzero shift for powers of two greater than one.
int powerOfTwoShift(int64_t value) {
  if (value <= 1 || (value & (value - 1)) != 0)
    return 0;
  int shift = 0;
  while (value > 1) {
    value >>= 1;
    ++shift;
  }
  return shift;
}

constexpr uint32_t maxMagnitude = 1u << 31;

uint32_t magnitude(int32_t x) {
  return x < 0 ? 0u - x : x;
}

// Conservative |value| bound for modular arithmetic. A small search budget
// limits work on shared expressions and cuts cycles at loop phis.
uint32_t magnitudeBound(const ir::Value *value, unsigned &budget) {
  if (!budget)
    return maxMagnitude;
  --budget;
  if (auto *c = dynamic_cast<const ir::ConstantInt *>(value))
    return magnitude(c->getValue());
  auto *inst = dynamic_cast<const ir::Instruction *>(value);
  if (!inst)
    return maxMagnitude;

  switch (inst->getOpCode()) {
  case ir::OpCode::Phi: {
    uint32_t bound = 0;
    for (auto *input : inst->getOperands()) {
      bound = std::max(bound, magnitudeBound(input, budget));
      if (bound == maxMagnitude)
        break;
    }
    return bound;
  }
  case ir::OpCode::SDiv:
  case ir::OpCode::SRem: {
    auto *c = dynamic_cast<ir::ConstantInt *>(inst->getOperand(1));
    if (!c || c->isZero())
      return maxMagnitude;
    const auto d = magnitude(c->getValue());
    return inst->getOpCode() == ir::OpCode::SRem ? d - 1 : maxMagnitude / d;
  }
  case ir::OpCode::Add:
  case ir::OpCode::Sub: {
    uint64_t sum = magnitudeBound(inst->getOperand(0), budget);
    sum += magnitudeBound(inst->getOperand(1), budget);
    return std::min<uint64_t>(maxMagnitude, sum);
  }
  default:
    return maxMagnitude;
  }
}

bool singleReductionSuffices(const ir::Value *dividend, uint32_t d) {
  unsigned budget = 16;
  const auto bound = magnitudeBound(dividend, budget);
  return bound < maxMagnitude && bound < 2u * d;
}

struct SignedMagic {
  int32_t multiplier;
  int shift;
};

// For a positive non-power-of-two d, round P/d up to m. Choose P so that
// 0 < m*d - P <= P/2^31. For 0 <= x < 2^31, the extra error in x*m/P is
// less than 1/d, so floor gives x/d exactly. For negative x (including
// INT_MIN) floor gives one less than the quotient truncated toward zero.
// At shift ceil(log2(d)) - 1 the error is below d and the bound is at
// least d, so the search stops by shift 30 with a 32-bit multiplier.
SignedMagic signedMagic(uint32_t d) {
  for (int shift = 0;; ++shift) {
    const uint64_t power = uint64_t{1} << (32 + shift);
    const uint64_t multiplier = power / d + 1;
    if (multiplier * d - power <= (power >> 31))
      return {ir::signedI32(static_cast<uint32_t>(multiplier)), shift};
  }
}

// A branch can use flags directly if it is the adjacent compare's only user.
const ir::ICmpInst *fusedComparison(const ir::BasicBlock &block) {
  const auto &insts = block.getInstructions();
  if (insts.size() < 2)
    return nullptr;
  auto *branch = dynamic_cast<const ir::BranchInst *>(insts.back().get());
  auto *cmp = dynamic_cast<const ir::ICmpInst *>(insts[insts.size() - 2].get());
  if (branch && branch->isConditional() && cmp && cmp->getUsers().size() == 1 &&
      branch->getOperand(0) == cmp)
    return cmp;
  return nullptr;
}

bool foldsIntoMemory(const ir::GetElementPtrInst &gep) {
  // Multiple accesses in the same block can share one addressing mode.
  // Materialize escaping addresses and loop-invariant bases only once.
  for (auto *use : gep.getUsers()) {
    auto *user = dynamic_cast<const ir::Instruction *>(use);
    if (!user || user->getParent() != gep.getParent())
      return false;
    if (user->getOpCode() != ir::OpCode::Load &&
        !(user->getOpCode() == ir::OpCode::Store &&
          user->getOperand(1) == &gep))
      return false;
  }
  return true;
}

// A single-use index of the form i +/- c can contribute c directly to
// the displacement. Both the arithmetic and the x86 address wrap at 32 bits.
bool foldsIntoIndex(const ir::Instruction &inst) {
  return (inst.getOpCode() == ir::OpCode::Add ||
          inst.getOpCode() == ir::OpCode::Sub) &&
         dynamic_cast<ir::ConstantInt *>(inst.getOperand(1)) &&
         inst.getUsers().size() == 1 &&
         dynamic_cast<ir::GetElementPtrInst *>(*inst.getUsers().begin());
}

// Consume the load in the immediately following instruction. Adjacency
// ensures that no store or call can intervene.
bool foldsIntoUser(const ir::Instruction &load, const ir::Instruction &next) {
  if (load.getOpCode() != ir::OpCode::Load || load.getUsers().size() != 1 ||
      *load.getUsers().begin() != &next)
    return false;
  auto op = next.getOpCode();
  return op == ir::OpCode::ICmp ||
         ((op == ir::OpCode::Add || op == ir::OpCode::Sub ||
           op == ir::OpCode::Mul) &&
          next.getOperand(1) == &load);
}

Cond condition(ir::ICmpPred pred) {
  switch (pred) {
  case ir::ICmpPred::EQ:
    return Cond::E;
  case ir::ICmpPred::NE:
    return Cond::NE;
  case ir::ICmpPred::SLT:
    return Cond::L;
  case ir::ICmpPred::SLE:
    return Cond::LE;
  case ir::ICmpPred::SGT:
    return Cond::G;
  case ir::ICmpPred::SGE:
    return Cond::GE;
  }
  throw std::logic_error("invalid comparison predicate");
}

struct Copy {
  MOperand dst;
  MOperand src;
};

// A copy can overwrite its destination once all readers of its old value
// have run. In a cycle, keep one pending source in a temporary to free it.
void emitCopies(MFunction &function, MBasicBlock &block,
                std::vector<Copy> copies) {
  std::unordered_map<uint32_t, size_t> writer;
  std::vector<size_t> readers(copies.size(), 0);
  for (size_t i = 0; i < copies.size(); ++i)
    writer.emplace(copies[i].dst.reg.id, i);
  for (const auto &copy : copies) {
    if (copy.src.kind != OperandKind::VirtualReg)
      continue;
    auto it = writer.find(copy.src.reg.id);
    if (it != writer.end())
      ++readers[it->second];
  }

  std::vector<size_t> ready;
  for (size_t i = 0; i < readers.size(); ++i) {
    if (readers[i] == 0)
      ready.push_back(i);
  }
  auto release = [&](const MOperand &src) {
    if (src.kind != OperandKind::VirtualReg)
      return;
    auto it = writer.find(src.reg.id);
    if (it != writer.end() && --readers[it->second] == 0)
      ready.push_back(it->second);
  };

  size_t nextCycle = 0;
  while (!writer.empty()) {
    if (ready.empty()) {
      while (!writer.count(copies[nextCycle].dst.reg.id))
        ++nextCycle;
      auto &src = copies[nextCycle].src;
      auto temp = function.newVReg();
      block.insts.push_back({MOpcode::Mov, {temp, src}});
      release(src);
      src = temp;
    }
    size_t i = ready.back();
    ready.pop_back();
    const auto &copy = copies[i];
    block.insts.push_back({MOpcode::Mov, {copy.dst, copy.src}});
    writer.erase(copy.dst.reg.id);
    release(copy.src);
  }
}

class FunctionLowering {
public:
  FunctionLowering(MFunction &out, size_t functionId,
                   const StaticArrays &staticArrays)
      : out_(out),
        staticArrays_(staticArrays),
        labelPrefix_("L_f" + std::to_string(functionId) + "_b") {}

  void run(const ir::Function &function) {
    // Number source blocks first. Edge trampolines are appended as needed.
    for (const auto &block : function.getBlocks())
      blocks_.emplace(block.get(), newBlock());

    // The first cdecl argument follows saved EBP and the return address.
    for (const auto &arg : function.getArgs()) {
      if (arg->hasUses())
        emit(MOpcode::Mov,
             {value(arg.get()), MOperand::stack(8 + 4 * arg->getArgNo())});
    }
    for (const auto &block : function.getBlocks()) {
      current_ = blocks_.at(block.get());
      const auto *fused = fusedComparison(*block);
      const auto &insts = block->getInstructions();
      for (size_t i = 0; i < insts.size(); ++i) {
        const auto *inst = insts[i].get();
        if (inst == fused || foldsIntoIndex(*inst))
          continue;
        if (i + 1 < insts.size() && foldsIntoUser(*inst, *insts[i + 1]))
          operands_.emplace(inst, memory(inst->getOperand(0)));
        else
          lowerInstruction(*inst, fused);
      }
    }
  }

private:
  size_t newBlock() {
    size_t id = out_.blocks.size();
    out_.blocks.push_back({labelPrefix_ + std::to_string(id)});
    return id;
  }

  void emit(MOpcode op, std::vector<MOperand> operands = {},
            Cond cond = Cond::E, bool returnsValue = false) {
    out_.blocks[current_].insts.push_back(
        {op, std::move(operands), cond, returnsValue});
  }

  // Loop-carried values can be referenced before their definitions. Give
  // each one a stable virtual register on first use.
  MOperand value(const ir::Value *v) {
    if (const auto *integer = dynamic_cast<const ir::ConstantInt *>(v))
      return MOperand::imm(integer->getValue());
    if (dynamic_cast<const ir::ConstantZero *>(v))
      return MOperand::imm(0);
    if (const auto *global = dynamic_cast<const ir::GlobalVariable *>(v))
      return MOperand::globalAddr(global->getName());
    auto it = operands_.find(v);
    if (it != operands_.end())
      return it->second;
    return operands_.emplace(v, out_.newVReg()).first->second;
  }

  MOperand inRegister(MOperand src) {
    if (src.isReg())
      return src;
    auto tmp = out_.newVReg();
    emit(MOpcode::Mov, {tmp, src});
    return tmp;
  }

  MOperand memory(const ir::Value *ptr) {
    auto folded = foldedAddresses_.find(ptr);
    if (folded != foldedAddresses_.end())
      return folded->second;
    if (const auto *global = dynamic_cast<const ir::GlobalVariable *>(ptr))
      return MOperand::globalMem(global->getName());
    return MOperand::mem(inRegister(value(ptr)).reg);
  }

  void lowerAlloca(const ir::AllocaInst &alloc) {
    auto object = staticArrays_.find(&alloc);
    if (object != staticArrays_.end()) {
      operands_.emplace(&alloc, MOperand::globalAddr(object->second));
      return;
    }
    const auto bytes = alloc.getAllocatedType()->sizeInBytes();
    emit(MOpcode::Lea, {value(&alloc), out_.allocateStack(bytes)});
  }

  void lowerDivRemByPowerOfTwo(const MOperand &dst, const MOperand &lhs,
                               int shift, bool remainder) {
    // Adding d - 1 only for negative x makes the shift round toward zero.
    // For a remainder, masking gives q*d without two dependent shifts.
    const auto x = inRegister(lhs);
    const uint32_t d = 1u << shift;
    const auto biased = remainder ? out_.newVReg() : dst;
    emit(MOpcode::Lea, {biased, MOperand::mem(x.reg, d - 1)});
    emit(MOpcode::Test, {x, x});
    emit(MOpcode::Cmov, {biased, x}, Cond::GE);
    if (remainder) {
      emit(MOpcode::And, {biased, MOperand::imm(ir::signedI32(0u - d))});
      emit(MOpcode::Mov, {dst, x});
      emit(MOpcode::Sub, {dst, biased});
    } else {
      emit(MOpcode::Sar, {dst, MOperand::imm(shift)});
    }
  }

  void lowerMagicDivRem(const MOperand &dst, const MOperand &x, uint32_t d,
                        bool remainder) {
    const auto eax = MOperand::physical(PhysReg::EAX);
    const auto edx = MOperand::physical(PhysReg::EDX);
    const auto magic = signedMagic(d);
    emit(MOpcode::Mov, {eax, MOperand::imm(magic.multiplier)});
    emit(MOpcode::Imul, {x});
    // IMUL interprets a multiplier with bit 31 set as m - 2^32.
    if (magic.multiplier < 0)
      emit(MOpcode::Add, {edx, x});
    emit(MOpcode::Mov, {eax, x});
    if (magic.shift)
      emit(MOpcode::Sar, {edx, MOperand::imm(magic.shift)});
    // q = floor(x*m/P) + (x < 0). For x - q*d, we can apply
    // the sign correction to x in parallel with the multiply. Keep
    // the shorter sequence when IMUL already needs a correction.
    const bool correctDividend = remainder && magic.multiplier > 0;
    if (correctDividend) {
      emit(MOpcode::Sar, {eax, MOperand::imm(31)});
      emit(MOpcode::And, {eax, MOperand::imm(d)});
    } else {
      emit(MOpcode::Shr, {eax, MOperand::imm(31)});
      emit(MOpcode::Add, {edx, eax});
    }
    if (remainder) {
      emit(MOpcode::Imul, {edx, edx, MOperand::imm(d)});
      emit(MOpcode::Mov, {dst, x});
      if (correctDividend)
        emit(MOpcode::Sub, {dst, eax});
      emit(MOpcode::Sub, {dst, edx});
    } else {
      emit(MOpcode::Mov, {dst, edx});
    }
  }

  void lowerDivRem(const ir::BinaryInst &binary, const MOperand &dst,
                   const MOperand &lhs, const MOperand &rhs) {
    const bool remainder = binary.getOpCode() == ir::OpCode::SRem;
    const auto eax = MOperand::physical(PhysReg::EAX);
    const auto edx = MOperand::physical(PhysReg::EDX);
    if (rhs.kind != OperandKind::Imm32 || !rhs.value) {
      const auto divisor = inRegister(rhs);
      emit(MOpcode::Mov, {eax, lhs});
      emit(MOpcode::Cdq);
      emit(MOpcode::Idiv, {divisor});
      emit(MOpcode::Mov, {dst, remainder ? edx : eax});
      return;
    }

    // Division by -d flips only the quotient. Unsigned magnitude also
    // covers INT_MIN, which uses the power-of-two path with shift 31.
    const uint32_t d = magnitude(rhs.value);
    if (d == 1) {
      emit(MOpcode::Mov, {dst, remainder ? MOperand::imm(0) : lhs});
    } else if (int shift = powerOfTwoShift(d)) {
      lowerDivRemByPowerOfTwo(dst, lhs, shift, remainder);
    } else if (remainder && singleReductionSuffices(binary.getOperand(0), d)) {
      // For |x| < 2*d the quotient can only be -1, 0 or 1. Reduce
      // by one modulus in either direction, preserving the sign of x.
      emit(MOpcode::Mov, {dst, lhs});
      for (int32_t limit : {int32_t(d), -int32_t(d)}) {
        auto reduced = out_.newVReg();
        emit(MOpcode::Lea, {reduced, MOperand::mem(dst.reg, -limit)});
        emit(MOpcode::Cmp, {dst, MOperand::imm(limit)});
        emit(MOpcode::Cmov, {dst, reduced}, limit > 0 ? Cond::GE : Cond::LE);
      }
    } else {
      lowerMagicDivRem(dst, inRegister(lhs), d, remainder);
    }
    if (rhs.value < 0 && !remainder)
      emit(MOpcode::Neg, {dst});
  }

  void lowerBinary(const ir::BinaryInst &binary) {
    const auto dst = value(&binary);
    auto lhs = value(binary.getOperand(0));
    auto rhs = value(binary.getOperand(1));
    const auto op = binary.getOpCode();
    if (op == ir::OpCode::SDiv || op == ir::OpCode::SRem) {
      lowerDivRem(binary, dst, lhs, rhs);
      return;
    }
    if (op == ir::OpCode::Sub && lhs.kind == OperandKind::Imm32 && !lhs.value) {
      emit(MOpcode::Mov, {dst, rhs});
      emit(MOpcode::Neg, {dst});
      return;
    }
    if (op != ir::OpCode::Sub && lhs.kind == OperandKind::Imm32)
      std::swap(lhs, rhs);
    if (op == ir::OpCode::Mul && rhs.kind == OperandKind::Imm32) {
      if (int shift = powerOfTwoShift(rhs.value)) {
        emit(MOpcode::Mov, {dst, lhs});
        emit(MOpcode::Shl, {dst, MOperand::imm(shift)});
      } else {
        emit(MOpcode::Imul, {dst, inRegister(lhs), rhs});
      }
      return;
    }

    // LEA avoids a destructive add when both inputs have other users.
    if (op == ir::OpCode::Add && lhs.isReg() && rhs.isReg() &&
        binary.getOperand(0)->getUsers().size() > 1 &&
        binary.getOperand(1)->getUsers().size() > 1) {
      emit(MOpcode::Lea, {dst, MOperand::mem(lhs.reg, 0, rhs.reg)});
      return;
    }
    emit(MOpcode::Mov, {dst, lhs});
    if (op == ir::OpCode::Add)
      emit(MOpcode::Add, {dst, rhs});
    else if (op == ir::OpCode::Sub)
      emit(MOpcode::Sub, {dst, rhs});
    else
      emit(MOpcode::Imul, {dst, rhs});
  }

  MReg scaleIndex(const MOperand &index, uint32_t stride) {
    auto scaled = out_.newVReg();
    if (int shift = powerOfTwoShift(stride)) {
      emit(MOpcode::Mov, {scaled, index});
      emit(MOpcode::Shl, {scaled, MOperand::imm(shift)});
    } else {
      emit(MOpcode::Imul,
           {scaled, index, MOperand::imm(ir::signedI32(stride))});
    }
    return scaled.reg;
  }

  void lowerGEP(const ir::GetElementPtrInst &gep) {
    auto base = value(gep.getOperand(0));
    const ir::Type *element = gep.getSourceElementType();
    // Compute offsets modulo 2^32, including backward steps from an interior
    // pointer. The final displacement is printed as a signed value.
    uint32_t offset = 0;
    std::optional<MReg> index;
    int scale = 1;
    auto address = [&] {
      return MOperand::mem(inRegister(base).reg, ir::signedI32(offset), index,
                           scale);
    };
    auto materialize = [&](const MOperand &dst) {
      if (!index && !offset) {
        emit(MOpcode::Mov, {dst, base});
      } else if (base.kind == OperandKind::GlobalAddr && index && scale == 1 &&
                 !offset) {
        // Add the symbol's OFFSET to an already scaled row index.
        emit(MOpcode::Mov, {dst, MOperand::virt(index->id)});
        emit(MOpcode::Add, {dst, base});
      } else {
        emit(MOpcode::Lea, {dst, address()});
      }
    };
    for (size_t i = 1; i < gep.getNumOperands(); ++i) {
      if (i > 1)
        element = static_cast<const ir::ArrayType *>(element)->getElementType();
      const auto stride = static_cast<uint32_t>(element->sizeInBytes());
      auto *idx = gep.getOperand(i);
      if (auto *add = dynamic_cast<ir::BinaryInst *>(idx);
          add && foldsIntoIndex(*add)) {
        const uint32_t delta = value(add->getOperand(1)).value;
        offset +=
            (add->getOpCode() == ir::OpCode::Add ? delta : 0u - delta) * stride;
        idx = add->getOperand(0);
      }
      const auto term = value(idx);
      if (term.kind == OperandKind::Imm32) {
        offset += static_cast<uint32_t>(term.value) * stride;
        continue;
      }
      // One scaled index fits in an x86 memory operand. Materialize the
      // accumulated address only when another dynamic dimension needs it.
      if (index) {
        auto partial = out_.newVReg();
        materialize(partial);
        base = partial;
        offset = 0;
      }
      if (isAddressScale(stride)) {
        index = term.reg;
        scale = static_cast<int>(stride);
      } else {
        index = scaleIndex(term, stride);
        scale = 1;
      }
    }
    if (foldsIntoMemory(gep)) {
      auto operand = base.kind == OperandKind::GlobalAddr
                         ? MOperand::globalMem(
                               base.symbol, ir::signedI32(offset), index, scale)
                         : address();
      foldedAddresses_.emplace(&gep, std::move(operand));
    } else {
      materialize(value(&gep));
    }
  }

  void compare(const ir::ICmpInst &cmp) {
    auto lhs = value(cmp.getOperand(0));
    if (!lhs.isMemory())
      lhs = inRegister(lhs);
    emit(MOpcode::Cmp, {lhs, value(cmp.getOperand(1))});
  }

  void lowerCall(const ir::CallInst &call) {
    for (size_t i = call.getNumArgs(); i > 0; --i)
      emit(MOpcode::Push, {value(call.getOperand(i - 1))});
    const bool returnsValue = !call.getType()->isVoid();
    emit(MOpcode::Call, {MOperand::label(functionSymbol(*call.getCallee()))},
         Cond::E, returnsValue);
    if (call.getNumArgs())
      emit(MOpcode::Add, {MOperand::physical(PhysReg::ESP),
                          MOperand::imm(4 * call.getNumArgs())});
    if (returnsValue)
      emit(MOpcode::Mov, {value(&call), MOperand::physical(PhysReg::EAX)});
  }

  void lowerInstruction(const ir::Instruction &inst,
                        const ir::ICmpInst *fused) {
    switch (inst.getOpCode()) {
    case ir::OpCode::Alloca:
      lowerAlloca(static_cast<const ir::AllocaInst &>(inst));
      break;
    case ir::OpCode::Load:
      emit(MOpcode::Mov, {value(&inst), memory(inst.getOperand(0))});
      break;
    case ir::OpCode::Store:
      emit(MOpcode::Mov,
           {memory(inst.getOperand(1)), value(inst.getOperand(0))});
      break;
    case ir::OpCode::Add:
    case ir::OpCode::Sub:
    case ir::OpCode::Mul:
    case ir::OpCode::SDiv:
    case ir::OpCode::SRem:
      lowerBinary(static_cast<const ir::BinaryInst &>(inst));
      break;
    case ir::OpCode::ICmp: {
      const auto &cmp = static_cast<const ir::ICmpInst &>(inst);
      compare(cmp);
      emit(MOpcode::SetCC, {}, condition(cmp.getPredicate()));
      emit(MOpcode::Movzx, {value(&inst)});
      break;
    }
    case ir::OpCode::ZExt:
      emit(MOpcode::Mov, {value(&inst), value(inst.getOperand(0))});
      break;
    case ir::OpCode::GetElementPtr:
      lowerGEP(static_cast<const ir::GetElementPtrInst &>(inst));
      break;
    case ir::OpCode::Call:
      lowerCall(static_cast<const ir::CallInst &>(inst));
      break;
    case ir::OpCode::Ret:
      if (inst.getNumOperands())
        emit(MOpcode::Mov,
             {MOperand::physical(PhysReg::EAX), value(inst.getOperand(0))});
      emit(MOpcode::Ret, {}, Cond::E, inst.getNumOperands() != 0);
      break;
    case ir::OpCode::Phi:
      break; // The incoming edges define this value.
    case ir::OpCode::Br:
      lowerBranch(static_cast<const ir::BranchInst &>(inst), fused);
      break;
    }
  }

  size_t lowerEdge(const ir::BranchInst &br, size_t arm) {
    const auto *target = br.getSuccessors()[arm];
    const size_t destination = blocks_.at(target);
    const auto &instructions = target->getInstructions();
    if (instructions.empty() ||
        instructions.front()->getOpCode() != ir::OpCode::Phi)
      return destination;
    std::vector<Copy> copies;
    for (const auto &inst : instructions) {
      const auto *phi = dynamic_cast<const ir::PhiInst *>(inst.get());
      if (!phi)
        break;
      const auto incoming = phi->findIncomingIndex(br.getParent());
      if (!incoming)
        throw std::logic_error("missing phi predecessor");
      auto dst = value(phi);
      auto src = value(phi->getIncomingValue(*incoming));
      if (!(src == dst))
        copies.push_back({dst, src});
    }

    if (!br.isConditional()) {
      emitCopies(out_, out_.blocks[current_], std::move(copies));
      return destination;
    }

    // Split conditional edges with a trampoline. Even on a critical edge
    // the copies must run only when this particular arm is taken.
    const size_t edge = newBlock();
    auto &trampoline = out_.blocks[edge];
    emitCopies(out_, trampoline, std::move(copies));
    trampoline.insts.push_back(
        {MOpcode::Jmp, {MOperand::label(out_.blocks[destination].label)}});
    trampoline.successors = {destination};
    return edge;
  }

  void lowerBranch(const ir::BranchInst &br, const ir::ICmpInst *fused) {
    const size_t first = lowerEdge(br, 0);
    size_t last = first;
    if (br.isConditional()) {
      last = lowerEdge(br, 1);
      Cond cond = Cond::NE;
      if (fused) {
        compare(*fused);
        cond = condition(fused->getPredicate());
      } else {
        auto reg = inRegister(value(br.getOperand(0)));
        emit(MOpcode::Test, {reg, reg});
      }
      emit(MOpcode::Jcc, {MOperand::label(out_.blocks[first].label)}, cond);
      out_.blocks[current_].successors.push_back(first);
    }
    emit(MOpcode::Jmp, {MOperand::label(out_.blocks[last].label)});
    out_.blocks[current_].successors.push_back(last);
  }

  MFunction &out_;
  const StaticArrays &staticArrays_;
  std::string labelPrefix_;
  std::unordered_map<const ir::BasicBlock *, size_t> blocks_;
  std::unordered_map<const ir::Value *, MOperand> operands_;
  std::unordered_map<const ir::Value *, MOperand> foldedAddresses_;
  size_t current_ = 0;
};

} // namespace

MModule CodeGen::lower(const ir::Module &module) {
  MModule result;
  for (const auto &global : module.getGlobals()) {
    MGlobal data{global->getName(), global->getValueType()->sizeInBytes() / 4};
    if (!global->isZeroInitialized()) {
      data.values.reserve(data.elementCount);
      flattenInitializer(*global->getInitializer(), data.values);
    }
    result.globals.push_back(std::move(data));
  }
  const auto staticArrays = allocateStaticArrays(module, result);
  for (const auto &function : module.getFunctions()) {
    if (function->isDeclaration()) {
      result.externs.push_back(functionSymbol(*function));
    } else {
      const size_t id = result.functions.size();
      result.functions.push_back({functionSymbol(*function)});
      FunctionLowering(result.functions.back(), id, staticArrays)
          .run(*function);
    }
  }
  return result;
}

} // namespace sysy::backend
