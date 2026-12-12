#include "CodeGen.h"
#include "ir/Module.h"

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
  if (const auto *integer = dynamic_cast<const ir::ConstantInt *>(&value)) {
    words.push_back(integer->getValue());
  } else if (const auto *array =
                 dynamic_cast<const ir::ConstantArray *>(&value)) {
    for (size_t i = 0; i < array->getNumElements(); ++i)
      flattenInitializer(*array->getElement(i), words);
  } else {
    words.insert(words.end(), value.getType()->sizeInBytes() / 4, 0);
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
  if (gep.getUsers().size() != 1)
    return false;
  const auto *user =
      dynamic_cast<const ir::Instruction *>(*gep.getUsers().begin());
  if (!user || user->getParent() != gep.getParent())
    return false;
  return user->getOpCode() == ir::OpCode::Load ||
         (user->getOpCode() == ir::OpCode::Store &&
          user->getOperand(1) == &gep);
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
      for (const auto &inst : block->getInstructions()) {
        if (inst.get() != fused)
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

  void lowerDivRem(const MOperand &dst, const MOperand &lhs,
                   const MOperand &rhs, bool remainder) {
    // IDIV consumes EDX:EAX and leaves the quotient in EAX, remainder in EDX.
    const auto eax = MOperand::physical(PhysReg::EAX);
    const auto ecx = MOperand::physical(PhysReg::ECX);
    emit(MOpcode::Mov, {eax, lhs});
    emit(MOpcode::Cdq);
    emit(MOpcode::Mov, {ecx, rhs});
    emit(MOpcode::Idiv, {ecx});
    emit(MOpcode::Mov,
         {dst, remainder ? MOperand::physical(PhysReg::EDX) : eax});
  }

  void lowerDivRemByPowerOfTwo(const MOperand &dst, const MOperand &lhs,
                               int shift, bool remainder) {
    // Adding 2^shift - 1 to a negative dividend makes SAR round toward zero.
    const auto bias = out_.newVReg();
    emit(MOpcode::Mov, {bias, lhs});
    if (shift > 1)
      emit(MOpcode::Sar, {bias, MOperand::imm(31)});
    emit(MOpcode::Shr, {bias, MOperand::imm(32 - shift)});

    const auto quotient = remainder ? out_.newVReg() : dst;
    emit(MOpcode::Mov, {quotient, lhs});
    emit(MOpcode::Add, {quotient, bias});
    emit(MOpcode::Sar, {quotient, MOperand::imm(shift)});
    if (remainder) {
      const auto shifted = out_.newVReg();
      emit(MOpcode::Mov, {shifted, quotient});
      emit(MOpcode::Shl, {shifted, MOperand::imm(shift)});
      emit(MOpcode::Mov, {dst, lhs});
      emit(MOpcode::Sub, {dst, shifted});
    }
  }

  void lowerBinary(const ir::BinaryInst &binary) {
    const auto dst = value(&binary);
    auto lhs = value(binary.getOperand(0));
    auto rhs = value(binary.getOperand(1));
    const auto op = binary.getOpCode();
    int shift = rhs.kind == OperandKind::Imm32 ? powerOfTwoShift(rhs.value) : 0;
    if (op == ir::OpCode::Mul && !shift && lhs.kind == OperandKind::Imm32) {
      std::swap(lhs, rhs);
      shift = powerOfTwoShift(rhs.value);
    }
    if (op == ir::OpCode::SDiv || op == ir::OpCode::SRem) {
      const bool remainder = op == ir::OpCode::SRem;
      if (shift)
        lowerDivRemByPowerOfTwo(dst, lhs, shift, remainder);
      else
        lowerDivRem(dst, lhs, rhs, remainder);
      return;
    }

    emit(MOpcode::Mov, {dst, lhs});
    if (op == ir::OpCode::Add)
      emit(MOpcode::Add, {dst, rhs});
    else if (op == ir::OpCode::Sub)
      emit(MOpcode::Sub, {dst, rhs});
    else if (shift)
      emit(MOpcode::Shl, {dst, MOperand::imm(shift)});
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
    for (size_t i = 1; i < gep.getNumOperands(); ++i) {
      if (i > 1)
        element = static_cast<const ir::ArrayType *>(element)->getElementType();
      const auto stride = static_cast<uint32_t>(element->sizeInBytes());
      const auto term = value(gep.getOperand(i));
      if (term.kind == OperandKind::Imm32) {
        offset += static_cast<uint32_t>(term.value) * stride;
        continue;
      }
      // One scaled index fits in an x86 memory operand. Materialize the
      // accumulated address only when another dynamic dimension needs it.
      if (index) {
        auto partial = out_.newVReg();
        emit(MOpcode::Lea, {partial, address()});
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
    } else if (!index && !offset) {
      emit(MOpcode::Mov, {value(&gep), base});
    } else {
      emit(MOpcode::Lea, {value(&gep), address()});
    }
  }

  void compare(const ir::ICmpInst &cmp) {
    const auto lhs = inRegister(value(cmp.getOperand(0)));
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
