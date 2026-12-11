#pragma once

#include "InitValFlattener.h"
#include "SysYParserBaseVisitor.h"
#include "ir/IRBuilder.h"

namespace sysy::frontend {
class IRGenVisitor final : public SysYParserBaseVisitor {
public:
  explicit IRGenVisitor(ir::Module &module);
  std::any visitCompUnit(SysYParser::CompUnitContext *ctx) override;
  std::any visitFuncDef(SysYParser::FuncDefContext *ctx) override;
  std::any visitConstDef(SysYParser::ConstDefContext *ctx) override;
  std::any visitVarDef(SysYParser::VarDefContext *ctx) override;
  std::any visitStmt(SysYParser::StmtContext *ctx) override;

private:
  void declareFunction(SysYParser::FuncDefContext *ctx);
  VarSymbol variable(const std::vector<SysYParser::ConstExpContext *> &extents);
  void initializeLocal(const VarSymbol &symbol,
                       const std::vector<int32_t> &values,
                       const std::vector<SysYParser::ExpContext *> &dynamic);
  void zeroFill(ir::Value *base, size_t size);
  void blockItems(SysYParser::BlockContext *ctx);
  void branchIfOpen(ir::BasicBlock *target);
  void genCond(SysYParser::CondContext *ctx, ir::BasicBlock *yes,
               ir::BasicBlock *no);
  ir::Value *address(SysYParser::LValContext *ctx, const VarSymbol &symbol);
  ir::Value *read(SysYParser::LValContext *ctx);
  ir::Value *gen(SysYParser::ExpContext *ctx) { return gen(ctx->addExp()); }
  ir::Value *gen(SysYParser::UnaryExpContext *ctx);
  ir::Value *gen(SysYParser::MulExpContext *ctx);
  ir::Value *gen(SysYParser::AddExpContext *ctx);
  ir::Value *gen(SysYParser::RelExpContext *ctx);
  ir::Value *gen(SysYParser::EqExpContext *ctx);
  template <class Term>
  ir::Value *genChain(antlr4::ParserRuleContext *ctx,
                      const std::vector<Term *> &terms);
  ir::Value *asInt(ir::Value *value);
  ir::Module &module_;
  ir::IRContext &ctx_;
  ir::IRBuilder builder_;
  SymbolTable symbols_;
  ConstEvaluator constants_{symbols_};
  ir::Function *currentFunc_ = nullptr;
  std::vector<std::pair<ir::BasicBlock *, ir::BasicBlock *>> loops_;
};
} // namespace sysy::frontend
