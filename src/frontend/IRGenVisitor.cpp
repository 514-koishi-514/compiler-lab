#include "IRGenVisitor.h"
#include "InitValFlattener.h"
#include "ir/Module.h"

#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

namespace sysy::frontend {
using namespace ir;

namespace {

size_t dimension(int32_t n) {
  if (n <= 0)
    throw std::invalid_argument("array dimension must be positive");
  return static_cast<size_t>(n);
}

Type *arrayType(IRContext &ctx, const std::vector<size_t> &dims) {
  Type *type = ctx.getInt32Type();
  for (auto it = dims.rbegin(); it != dims.rend(); ++it)
    type = ctx.getArrayType(type, *it);
  return type;
}

// A loop keeps large, sparse initializers compact. Dynamic slots still need
// their expressions evaluated exactly once, in source order.
bool needsZeroFill(const std::vector<int32_t> &values,
                   const std::vector<SysYParser::ExpContext *> &dynamic) {
  constexpr size_t inlineLimit = 16;
  if (values.size() <= inlineLimit)
    return false;
  for (size_t i = 0; i < values.size(); ++i) {
    if (values[i] == 0 && (dynamic.empty() || !dynamic[i]))
      return true;
  }
  return false;
}

} // namespace

IRGenVisitor::IRGenVisitor(Module &module)
    : module_(module), ctx_(module.getContext()), builder_(ctx_) {
  Type *integer = ctx_.getInt32Type();
  Type *pointer = ctx_.getPointerType(integer);
  Type *unit = ctx_.getVoidType();
  auto builtin = [&](const char *name, Type *result,
                     std::vector<Type *> params) {
    auto *fn = module_.addFunction(name, ctx_.getFunctionType(result, params));
    symbols_.defineFunc(name, {fn, result->isVoid(), {}});
  };
  builtin("getint", integer, {});
  builtin("getch", integer, {});
  builtin("getarray", integer, {pointer});
  builtin("putint", unit, {integer});
  builtin("putch", unit, {integer});
  builtin("putarray", unit, {integer, pointer});
}

std::any IRGenVisitor::visitCompUnit(SysYParser::CompUnitContext *ctx) {
  // Array parameter extents may depend on preceding global declarations.
  for (auto *child : ctx->children) {
    if (auto *decl = dynamic_cast<SysYParser::DeclContext *>(child)) {
      visit(decl);
    } else if (auto *fn = dynamic_cast<SysYParser::FuncDefContext *>(child)) {
      declareFunction(fn);
    }
  }
  for (auto *fn : ctx->funcDef())
    visitFuncDef(fn);
  return {};
}

void IRGenVisitor::declareFunction(SysYParser::FuncDefContext *ctx) {
  std::vector<Type *> types;
  std::vector<std::vector<size_t>> paramDims;
  if (auto *params = ctx->funcFParams()) {
    for (auto *param : params->funcFParam()) {
      auto &dims = paramDims.emplace_back();
      Type *type = ctx_.getInt32Type();
      if (!param->L_BRACKT().empty()) {
        for (auto *extent : param->exp())
          dims.push_back(dimension(constants_.evaluate(extent)));
        type = ctx_.getPointerType(arrayType(ctx_, dims));
        dims.insert(dims.begin(), 0);
      }
      types.push_back(type);
    }
  }
  Type *result = ctx_.getInt32Type();
  if (ctx->funcType()->VOID())
    result = ctx_.getVoidType();
  auto name = ctx->IDENT()->getText();
  auto *fn = module_.addFunction(name, ctx_.getFunctionType(result, types));
  symbols_.defineFunc(name, {fn, result->isVoid(), std::move(paramDims)});
}

void IRGenVisitor::bindParameters(SysYParser::FuncFParamsContext *params,
                                  const FuncSymbol &function) {
  const auto declarations = params->funcFParam();
  for (size_t i = 0; i < declarations.size(); ++i) {
    auto *arg = function.func->getArg(i);
    VarSymbol symbol;
    symbol.valueType = arg->getType();
    symbol.addr = builder_.createEntryAlloca(function.func, symbol.valueType);
    symbol.dims = function.paramDims[i];
    symbol.isParamArray = !symbol.dims.empty();
    builder_.createStore(arg, symbol.addr);
    symbols_.defineVar(declarations[i]->IDENT()->getText(), std::move(symbol));
  }
}

std::any IRGenVisitor::visitFuncDef(SysYParser::FuncDefContext *ctx) {
  const auto &fn = symbols_.lookupFunc(ctx->IDENT()->getText());
  currentFunc_ = fn.func;
  builder_.setInsertPoint(newBlock());
  symbols_.enterScope();
  if (auto *params = ctx->funcFParams())
    bindParameters(params, fn);
  genBlockItems(ctx->block());
  if (!builder_.getInsertBlock()->isTerminated()) {
    if (fn.isVoid)
      builder_.createRetVoid();
    else
      builder_.createRet(ctx_.getInt32(0));
  }
  symbols_.exitScope();
  currentFunc_ = nullptr;
  builder_.setInsertPoint(nullptr);
  return {};
}

VarSymbol IRGenVisitor::makeVariable(
    const std::vector<SysYParser::ConstExpContext *> &extents) {
  VarSymbol symbol;
  for (auto *extent : extents)
    symbol.dims.push_back(dimension(constants_.evaluate(extent)));
  symbol.valueType = arrayType(ctx_, symbol.dims);
  // Allocate once even inside a loop, but initialize at the declaration.
  if (!symbols_.isGlobalScope())
    symbol.addr = builder_.createEntryAlloca(currentFunc_, symbol.valueType);
  return symbol;
}

std::any IRGenVisitor::visitConstDef(SysYParser::ConstDefContext *ctx) {
  auto name = ctx->IDENT()->getText();
  auto symbol = makeVariable(ctx->constExp());
  symbol.isConst = true;
  auto values =
      InitValFlattener::flatten(ctx->constInitVal(), symbol.dims, constants_);
  if (symbols_.isGlobalScope()) {
    auto *init =
        InitValFlattener::buildConstant(module_, symbol.valueType, values);
    symbol.addr = module_.addGlobalVariable(name, symbol.valueType, true, init);
  } else {
    initializeLocal(symbol, values, {});
  }
  if (symbol.dims.empty())
    symbol.constVal = values.front();
  else
    symbol.constArrayValues = std::move(values);
  symbols_.defineVar(name, std::move(symbol));
  return {};
}

std::any IRGenVisitor::visitVarDef(SysYParser::VarDefContext *ctx) {
  auto name = ctx->IDENT()->getText();
  auto &symbol = symbols_.defineVar(name, makeVariable(ctx->constExp()));
  const bool global = symbols_.isGlobalScope();
  std::vector<SysYParser::ExpContext *> exprs;
  std::vector<int32_t> values;
  if (auto *init = ctx->initVal()) {
    exprs = InitValFlattener::flatten(init, symbol.dims);
    values.resize(exprs.size());
    for (size_t i = 0; i < exprs.size(); ++i) {
      if (!exprs[i])
        continue;
      if (global) {
        values[i] = constants_.evaluate(exprs[i]);
      } else if (auto value = constants_.tryEvaluate(exprs[i])) {
        values[i] = *value;
        exprs[i] = nullptr;
      }
    }
  }
  if (global) {
    Constant *init = nullptr;
    if (!values.empty())
      init = InitValFlattener::buildConstant(module_, symbol.valueType, values);
    symbol.addr =
        module_.addGlobalVariable(name, symbol.valueType, false, init);
  } else if (!values.empty()) {
    initializeLocal(symbol, values, exprs);
  }
  return {};
}

void IRGenVisitor::initializeLocal(
    const VarSymbol &symbol, const std::vector<int32_t> &values,
    const std::vector<SysYParser::ExpContext *> &dynamic) {
  auto *zero = ctx_.getInt32(0);
  Value *base = symbol.addr;
  if (!symbol.dims.empty())
    base = builder_.createGEP(
        base, std::vector<Value *>(symbol.dims.size() + 1, zero));
  const bool cleared = needsZeroFill(values, dynamic);
  if (cleared)
    zeroFill(base, values.size());

  for (size_t i = 0; i < values.size(); ++i) {
    auto *expr = dynamic.empty() ? nullptr : dynamic[i];
    if (cleared && !expr && values[i] == 0)
      continue;
    auto *value = expr ? gen(expr) : ctx_.getInt32(values[i]);
    auto *dest = symbol.dims.empty()
                     ? base
                     : builder_.createGEP(base, {ctx_.getInt32(i)});
    builder_.createStore(value, dest);
  }
}

void IRGenVisitor::zeroFill(Value *base, size_t size) {
  if (size > static_cast<size_t>(std::numeric_limits<int32_t>::max()))
    throw std::invalid_argument("array too large for i32 index");
  auto *start = builder_.getInsertBlock();
  auto *test = newBlock();
  auto *body = newBlock();
  auto *end = newBlock();
  auto *zero = ctx_.getInt32(0);
  builder_.createBr(test);

  builder_.setInsertPoint(test);
  auto *index = builder_.createPhi(ctx_.getInt32Type());
  index->addIncoming(zero, start);
  auto *inBounds =
      builder_.createICmp(ICmpPred::SLT, index, ctx_.getInt32(size));
  builder_.createCondBr(inBounds, body, end);

  builder_.setInsertPoint(body);
  builder_.createStore(zero, builder_.createGEP(base, {index}));
  index->addIncoming(builder_.createAdd(index, ctx_.getInt32(1)), body);
  builder_.createBr(test);
  builder_.setInsertPoint(end);
}

SysYParser::StmtContext *IRGenVisitor::nextStmt(BlockItems &block) {
  while (block.index < block.items.size() &&
         !builder_.getInsertBlock()->isTerminated()) {
    auto *item = block.items[block.index++];
    if (auto *stmt = item->stmt())
      return stmt;
    visit(item->decl());
  }
  return nullptr;
}

void IRGenVisitor::genBlockItems(SysYParser::BlockContext *ctx) {
  BlockItems block(ctx);
  while (auto *stmt = nextStmt(block))
    emitStmt(stmt);
}

BasicBlock *IRGenVisitor::newBlock() {
  return currentFunc_->createBasicBlock();
}

void IRGenVisitor::branchIfOpen(BasicBlock *target) {
  if (!builder_.getInsertBlock()->isTerminated())
    builder_.createBr(target);
}

std::any IRGenVisitor::visitStmt(SysYParser::StmtContext *ctx) {
  emitStmt(ctx);
  return {};
}

void IRGenVisitor::emitStmt(SysYParser::StmtContext *ctx) {
  // Save the work after each child on the heap. This also handles else-if
  // chains iteratively, retaining the original join block for each arm.
  while (ctx) {
    if (auto *block = ctx->block()) {
      symbols_.enterScope();
      pending_.emplace_back(std::in_place_type<BlockItems>, block);
    } else if (ctx->IF()) {
      auto *thenBlock = newBlock();
      auto *end = newBlock();
      auto *elseStmt = ctx->stmt(1);
      auto *elseBlock = elseStmt ? newBlock() : end;
      genCond(ctx->cond(), thenBlock, elseBlock);
      pending_.emplace_back(IfArm{end, elseBlock, elseStmt});
      builder_.setInsertPoint(thenBlock);
      ctx = ctx->stmt(0);
      continue;
    } else if (ctx->WHILE()) {
      auto *test = newBlock();
      auto *body = newBlock();
      auto *end = newBlock();
      builder_.createBr(test);
      builder_.setInsertPoint(test);
      genCond(ctx->cond(), body, end);
      pending_.emplace_back(loop_);
      loop_ = {test, end};
      builder_.setInsertPoint(body);
      ctx = ctx->stmt(0);
      continue;
    } else if (ctx->BREAK() || ctx->CONTINUE()) {
      if (!loop_.onBreak)
        throw std::invalid_argument("loop jump outside loop");
      builder_.createBr(ctx->BREAK() ? loop_.onBreak : loop_.onContinue);
    } else if (ctx->RETURN()) {
      auto *result = currentFunc_->getFunctionType()->getReturnType();
      auto *expr = ctx->exp();
      auto *value = expr ? gen(expr) : nullptr;
      if ((value && value->getType() != result) ||
          (!value && !result->isVoid()))
        throw std::invalid_argument("return type does not match function");
      if (value)
        builder_.createRet(value);
      else
        builder_.createRetVoid();
    } else if (auto *lval = ctx->lVal()) {
      auto *dest = assignmentAddress(lval);
      builder_.createStore(gen(ctx->exp()), dest);
    } else if (auto *expr = ctx->exp()) {
      gen(expr);
    }

    ctx = resumeStmt();
  }
}

SysYParser::StmtContext *IRGenVisitor::resumeStmt() {
  while (!pending_.empty()) {
    auto &frame = pending_.back();
    if (auto *block = std::get_if<BlockItems>(&frame)) {
      if (auto *stmt = nextStmt(*block))
        return stmt;
      symbols_.exitScope();
    } else if (auto *arm = std::get_if<IfArm>(&frame)) {
      branchIfOpen(arm->end);
      if (arm->elseStmt) {
        builder_.setInsertPoint(arm->elseBlock);
        return std::exchange(arm->elseStmt, nullptr);
      }
      builder_.setInsertPoint(arm->end);
    } else {
      branchIfOpen(loop_.onContinue);
      builder_.setInsertPoint(loop_.onBreak);
      loop_ = std::get<LoopTargets>(frame);
    }
    pending_.pop_back();
  }
  return nullptr;
}

void IRGenVisitor::genCond(SysYParser::CondContext *ctx, BasicBlock *yes,
                           BasicBlock *no) {
  // A false term skips the rest of its && group. A true group skips the
  // remaining || groups, including any calls with side effects.
  auto groups = ctx->lOrExp()->lAndExp();
  for (size_t i = 0; i < groups.size(); ++i) {
    auto *onFalse = i + 1 == groups.size() ? no : newBlock();
    auto terms = groups[i]->eqExp();
    for (size_t j = 0; j < terms.size(); ++j) {
      auto *onTrue = j + 1 == terms.size() ? yes : newBlock();
      auto *value = gen(terms[j]);
      if (!value->getType()->isInt1())
        value = builder_.createICmp(ICmpPred::NE, value, ctx_.getInt32(0));
      builder_.createCondBr(value, onTrue, onFalse);
      if (onTrue != yes)
        builder_.setInsertPoint(onTrue);
    }
    if (onFalse != no)
      builder_.setInsertPoint(onFalse);
  }
}

Value *IRGenVisitor::assignmentAddress(SysYParser::LValContext *lval) {
  const auto &symbol = symbols_.lookupVar(lval->IDENT()->getText());
  if (symbol.isConst || lval->exp().size() != symbol.dims.size())
    throw std::invalid_argument("assignment requires a mutable scalar");
  return address(lval, symbol);
}

Value *IRGenVisitor::address(SysYParser::LValContext *ctx,
                             const VarSymbol &symbol) {
  Value *base = symbol.addr;
  if (symbol.isParamArray)
    base = builder_.createLoad(base);
  auto subscripts = ctx->exp();
  if (subscripts.empty())
    return base;
  std::vector<Value *> indices;
  // A parameter already points at a row. For array storage the first GEP
  // index selects the array itself before indexing into that row.
  if (!symbol.isParamArray)
    indices.push_back(ctx_.getInt32(0));
  for (auto *subscript : subscripts)
    indices.push_back(gen(subscript));
  return builder_.createGEP(base, indices);
}

Value *IRGenVisitor::read(SysYParser::LValContext *ctx) {
  const auto &symbol = symbols_.lookupVar(ctx->IDENT()->getText());
  auto *ptr = address(ctx, symbol);
  const size_t count = ctx->exp().size();
  if (symbol.isParamArray && count == 0)
    return ptr; // Already decayed by caller.
  if (count == symbol.dims.size())
    return builder_.createLoad(ptr);
  auto *zero = ctx_.getInt32(0);
  return builder_.createGEP(ptr, {zero, zero});
}

Value *IRGenVisitor::gen(SysYParser::UnaryExpContext *ctx) {
  if (auto *primary = ctx->primaryExp()) {
    if (auto *nested = primary->exp())
      return gen(nested);
    if (auto *lval = primary->lVal())
      return read(lval);
    return ctx_.getInt32(ConstEvaluator::literal(primary->number()));
  }
  if (auto *inner = ctx->unaryExp()) {
    // Follow the unary chain once, then apply its operators inside out
    // using the parse tree's parent links instead of recursive calls.
    while (auto *next = inner->unaryExp())
      inner = next;
    auto *operand = gen(inner);
    auto *zero = ctx_.getInt32(0);
    while (inner != ctx) {
      inner = static_cast<SysYParser::UnaryExpContext *>(inner->parent);
      auto *op = inner->unaryOp();
      if (op->MINUS())
        operand = builder_.createSub(zero, operand);
      else if (op->NOT())
        operand = asInt(builder_.createICmp(ICmpPred::EQ, operand, zero));
    }
    return operand;
  }
  const auto &callee = symbols_.lookupFunc(ctx->IDENT()->getText());
  std::vector<Value *> args;
  if (auto *params = ctx->funcRParams()) {
    for (auto *arg : params->exp())
      args.push_back(gen(arg));
  }
  return builder_.createCall(callee.func, args);
}

Value *IRGenVisitor::asInt(Value *value) {
  return value->getType()->isInt1() ? builder_.createZExt(value) : value;
}

namespace {

const std::unordered_map<std::string, OpCode> arithmetic = {
    {"+", OpCode::Add},
    {"-", OpCode::Sub},
    {"*", OpCode::Mul},
    {"/", OpCode::SDiv},
    {"%", OpCode::SRem}};
const std::unordered_map<std::string, ICmpPred> comparisons = {
    {"<", ICmpPred::SLT},  {"<=", ICmpPred::SLE}, {">", ICmpPred::SGT},
    {">=", ICmpPred::SGE}, {"==", ICmpPred::EQ},  {"!=", ICmpPred::NE}};

} // namespace

template <class Term>
Value *IRGenVisitor::genChain(antlr4::ParserRuleContext *ctx,
                              const std::vector<Term *> &terms) {
  auto *lhs = gen(terms.front());
  for (size_t i = 1; i < terms.size(); ++i) {
    lhs = asInt(lhs);
    auto *rhs = asInt(gen(terms[i]));
    const auto op = ctx->children[2 * i - 1]->getText();
    if (auto it = arithmetic.find(op); it != arithmetic.end())
      lhs = builder_.createBinary(it->second, lhs, rhs);
    else
      lhs = builder_.createICmp(comparisons.at(op), lhs, rhs);
  }
  return lhs;
}

Value *IRGenVisitor::gen(SysYParser::MulExpContext *ctx) {
  if (ctx->children.size() == 1)
    return gen(ctx->unaryExp(0));
  return genChain(ctx, ctx->unaryExp());
}

Value *IRGenVisitor::gen(SysYParser::AddExpContext *ctx) {
  if (ctx->children.size() == 1)
    return gen(ctx->mulExp(0));
  return genChain(ctx, ctx->mulExp());
}

Value *IRGenVisitor::gen(SysYParser::RelExpContext *ctx) {
  return genChain(ctx, ctx->addExp());
}

Value *IRGenVisitor::gen(SysYParser::EqExpContext *ctx) {
  return genChain(ctx, ctx->relExp());
}

} // namespace sysy::frontend
