#include "IRGenVisitor.h"
#include <limits>
#include <stdexcept>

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
  // Resolve signatures against preceding declarations before lowering bodies.
  for (auto *child : ctx->children) {
    if (auto *decl = dynamic_cast<SysYParser::DeclContext *>(child))
      visit(decl);
    else if (auto *fn = dynamic_cast<SysYParser::FuncDefContext *>(child))
      declareFunction(fn);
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

std::any IRGenVisitor::visitFuncDef(SysYParser::FuncDefContext *ctx) {
  auto &fn = symbols_.lookupFunc(ctx->IDENT()->getText());
  currentFunc_ = fn.func;
  builder_.setInsertPoint(currentFunc_->createBasicBlock());
  symbols_.enterScope();
  if (auto *params = ctx->funcFParams()) {
    size_t i = 0;
    for (auto *param : params->funcFParam()) {
      auto *arg = currentFunc_->getArg(i);
      VarSymbol symbol;
      symbol.valueType = arg->getType();
      symbol.addr = builder_.createEntryAlloca(currentFunc_, symbol.valueType);
      symbol.dims = fn.paramDims[i++];
      symbol.isParamArray = !symbol.dims.empty();
      builder_.createStore(arg, symbol.addr);
      symbols_.defineVar(param->IDENT()->getText(), std::move(symbol));
    }
  }
  blockItems(ctx->block());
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

VarSymbol IRGenVisitor::variable(
    const std::vector<SysYParser::ConstExpContext *> &extents) {
  VarSymbol symbol;
  for (auto *extent : extents)
    symbol.dims.push_back(dimension(constants_.evaluate(extent)));
  symbol.valueType = arrayType(ctx_, symbol.dims);
  if (!symbols_.isGlobalScope())
    symbol.addr = builder_.createEntryAlloca(currentFunc_, symbol.valueType);
  return symbol;
}

std::any IRGenVisitor::visitConstDef(SysYParser::ConstDefContext *ctx) {
  auto name = ctx->IDENT()->getText();
  auto symbol = variable(ctx->constExp());
  symbol.isConst = true;
  auto values =
      InitValFlattener::flatten(ctx->constInitVal(), symbol.dims, constants_);
  if (symbols_.isGlobalScope())
    symbol.addr = module_.addGlobalVariable(
        name, symbol.valueType, true,
        InitValFlattener::buildConstant(module_, symbol.valueType, values));
  else
    initializeLocal(symbol, values, {});
  if (symbol.dims.empty())
    symbol.constVal = values.front();
  else
    symbol.constArrayValues = std::move(values);
  symbols_.defineVar(name, std::move(symbol));
  return {};
}

std::any IRGenVisitor::visitVarDef(SysYParser::VarDefContext *ctx) {
  auto name = ctx->IDENT()->getText();
  auto &symbol = symbols_.defineVar(name, variable(ctx->constExp()));
  std::vector<SysYParser::ExpContext *> exprs;
  std::vector<int32_t> values;
  if (auto *init = ctx->initVal()) {
    exprs = InitValFlattener::flatten(init, symbol.dims);
    values.resize(exprs.size());
    for (size_t i = 0; i < exprs.size(); ++i) {
      if (!exprs[i])
        continue;
      if (symbols_.isGlobalScope())
        values[i] = constants_.evaluate(exprs[i]);
      else if (auto value = constants_.tryEvaluate(exprs[i])) {
        values[i] = *value;
        exprs[i] = nullptr;
      }
    }
  }
  if (symbols_.isGlobalScope()) {
    Constant *init = values.empty() ? nullptr
                                    : InitValFlattener::buildConstant(
                                          module_, symbol.valueType, values);
    symbol.addr =
        module_.addGlobalVariable(name, symbol.valueType, false, init);
  } else if (!values.empty())
    initializeLocal(symbol, values, exprs);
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
  auto exprAt = [&](size_t i) {
    return dynamic.empty() ? nullptr : dynamic[i];
  };
  bool cleared = false;
  if (values.size() > 16) {
    for (size_t i = 0; i < values.size(); ++i) {
      if (!values[i] && !exprAt(i)) {
        zeroFill(base, values.size());
        cleared = true;
        break;
      }
    }
  }
  for (size_t i = 0; i < values.size(); ++i) {
    auto *expr = exprAt(i);
    if (cleared && !expr && !values[i])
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
  auto *test = currentFunc_->createBasicBlock();
  auto *body = currentFunc_->createBasicBlock();
  auto *end = currentFunc_->createBasicBlock();
  auto *zero = ctx_.getInt32(0);
  builder_.createBr(test);
  builder_.setInsertPoint(test);
  auto *index = builder_.createPhi(ctx_.getInt32Type());
  index->addIncoming(zero, start);
  builder_.createCondBr(
      builder_.createICmp(ICmpPred::SLT, index, ctx_.getInt32(size)), body,
      end);
  builder_.setInsertPoint(body);
  builder_.createStore(zero, builder_.createGEP(base, {index}));
  index->addIncoming(builder_.createAdd(index, ctx_.getInt32(1)), body);
  builder_.createBr(test);
  builder_.setInsertPoint(end);
}

void IRGenVisitor::blockItems(SysYParser::BlockContext *ctx) {
  for (auto *item : ctx->blockItem()) {
    if (builder_.getInsertBlock()->isTerminated())
      break;
    visit(item);
  }
}

void IRGenVisitor::branchIfOpen(BasicBlock *target) {
  if (!builder_.getInsertBlock()->isTerminated())
    builder_.createBr(target);
}

std::any IRGenVisitor::visitStmt(SysYParser::StmtContext *ctx) {
  if (auto *block = ctx->block()) {
    symbols_.enterScope();
    blockItems(block);
    symbols_.exitScope();
  } else if (ctx->IF()) {
    auto *yes = currentFunc_->createBasicBlock();
    auto *end = currentFunc_->createBasicBlock();
    auto *no = ctx->ELSE() ? currentFunc_->createBasicBlock() : end;
    genCond(ctx->cond(), yes, no);
    builder_.setInsertPoint(yes);
    visitStmt(ctx->stmt(0));
    branchIfOpen(end);
    if (ctx->ELSE()) {
      builder_.setInsertPoint(no);
      visitStmt(ctx->stmt(1));
      branchIfOpen(end);
    }
    builder_.setInsertPoint(end);
  } else if (ctx->WHILE()) {
    auto *test = currentFunc_->createBasicBlock();
    auto *body = currentFunc_->createBasicBlock();
    auto *end = currentFunc_->createBasicBlock();
    builder_.createBr(test);
    builder_.setInsertPoint(test);
    genCond(ctx->cond(), body, end);
    builder_.setInsertPoint(body);
    loops_.emplace_back(test, end);
    visitStmt(ctx->stmt(0));
    loops_.pop_back();
    branchIfOpen(test);
    builder_.setInsertPoint(end);
  } else if (ctx->BREAK() || ctx->CONTINUE()) {
    if (loops_.empty())
      throw std::invalid_argument("loop jump outside loop");
    builder_.createBr(ctx->BREAK() ? loops_.back().second
                                   : loops_.back().first);
  } else if (ctx->RETURN()) {
    auto *result = currentFunc_->getFunctionType()->getReturnType();
    auto *value = ctx->exp() ? gen(ctx->exp()) : nullptr;
    if ((value && value->getType() != result) || (!value && !result->isVoid()))
      throw std::invalid_argument("return type does not match function");
    if (value)
      builder_.createRet(value);
    else
      builder_.createRetVoid();
  } else if (auto *lval = ctx->lVal()) {
    auto &symbol = symbols_.lookupVar(lval->IDENT()->getText());
    if (symbol.isConst || lval->exp().size() != symbol.dims.size())
      throw std::invalid_argument("assignment requires a mutable scalar");
    auto *dest = address(lval, symbol);
    builder_.createStore(gen(ctx->exp()), dest);
  } else if (ctx->exp())
    gen(ctx->exp());
  return {};
}

void IRGenVisitor::genCond(SysYParser::CondContext *ctx, BasicBlock *yes,
                           BasicBlock *no) {
  auto groups = ctx->lOrExp()->lAndExp();
  for (size_t i = 0; i < groups.size(); ++i) {
    auto *onFalse =
        i + 1 == groups.size() ? no : currentFunc_->createBasicBlock();
    auto terms = groups[i]->eqExp();
    for (size_t j = 0; j < terms.size(); ++j) {
      auto *onTrue =
          j + 1 == terms.size() ? yes : currentFunc_->createBasicBlock();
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

Value *IRGenVisitor::address(SysYParser::LValContext *ctx,
                             const VarSymbol &symbol) {
  Value *base = symbol.addr;
  if (symbol.isParamArray)
    base = builder_.createLoad(base);
  auto subscripts = ctx->exp();
  if (subscripts.empty())
    return base;
  std::vector<Value *> indices;
  if (!symbol.isParamArray)
    indices.push_back(ctx_.getInt32(0));
  for (auto *subscript : subscripts)
    indices.push_back(gen(subscript));
  return builder_.createGEP(base, indices);
}

Value *IRGenVisitor::read(SysYParser::LValContext *ctx) {
  auto &symbol = symbols_.lookupVar(ctx->IDENT()->getText());
  Value *ptr = address(ctx, symbol);
  size_t count = ctx->exp().size();
  if (symbol.isParamArray && !count)
    return ptr; // Already decayed by caller.
  if (count == symbol.dims.size())
    return builder_.createLoad(ptr);
  auto *zero = ctx_.getInt32(0);
  return builder_.createGEP(ptr, {zero, zero});
}

Value *IRGenVisitor::gen(SysYParser::UnaryExpContext *ctx) {
  if (auto *primary = ctx->primaryExp()) {
    if (primary->exp())
      return gen(primary->exp());
    if (primary->lVal())
      return read(primary->lVal());
    return ctx_.getInt32(ConstEvaluator::literal(primary->number()));
  }
  if (auto *op = ctx->unaryOp()) {
    auto *operand = gen(ctx->unaryExp());
    auto *zero = ctx_.getInt32(0);
    if (op->MINUS())
      return builder_.createSub(zero, operand);
    if (op->NOT())
      return asInt(builder_.createICmp(ICmpPred::EQ, operand, zero));
    return operand;
  }
  auto &callee = symbols_.lookupFunc(ctx->IDENT()->getText());
  std::vector<Value *> args;
  if (auto *params = ctx->funcRParams())
    for (auto *arg : params->exp())
      args.push_back(gen(arg));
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
    auto op = ctx->children[2 * i - 1]->getText();
    auto it = arithmetic.find(op);
    if (it != arithmetic.end())
      lhs = builder_.createBinary(it->second, lhs, rhs);
    else
      lhs = builder_.createICmp(comparisons.at(op), lhs, rhs);
  }
  return lhs;
}

Value *IRGenVisitor::gen(SysYParser::MulExpContext *ctx) {
  return genChain(ctx, ctx->unaryExp());
}
Value *IRGenVisitor::gen(SysYParser::AddExpContext *ctx) {
  return genChain(ctx, ctx->mulExp());
}
Value *IRGenVisitor::gen(SysYParser::RelExpContext *ctx) {
  return genChain(ctx, ctx->addExp());
}
Value *IRGenVisitor::gen(SysYParser::EqExpContext *ctx) {
  return genChain(ctx, ctx->relExp());
}
} // namespace sysy::frontend
