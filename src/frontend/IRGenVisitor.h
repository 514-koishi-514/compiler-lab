#pragma once

#include "ConstEvaluator.h"
#include "SymbolTable.h"
#include "SysYParserBaseVisitor.h"
#include "ir/IRBuilder.h"

#include <any>
#include <cstddef>
#include <cstdint>
#include <variant>
#include <vector>

namespace sysy::ir {
class Module;
} // namespace sysy::ir

namespace sysy::frontend {

// Lower one SysY parse tree into a module. Declare functions before visiting
// their bodies so forward and recursive calls resolve to the same IR objects.
class IRGenVisitor final : public SysYParserBaseVisitor {
public:
  explicit IRGenVisitor(ir::Module &module);
  std::any visitCompUnit(SysYParser::CompUnitContext *ctx) override;
  std::any visitFuncDef(SysYParser::FuncDefContext *ctx) override;
  std::any visitConstDef(SysYParser::ConstDefContext *ctx) override;
  std::any visitVarDef(SysYParser::VarDefContext *ctx) override;
  std::any visitStmt(SysYParser::StmtContext *ctx) override;

private:
  struct LoopTargets {
    ir::BasicBlock *onContinue;
    ir::BasicBlock *onBreak;
  };

  void declareFunction(SysYParser::FuncDefContext *ctx);
  void bindParameters(SysYParser::FuncFParamsContext *params,
                      const FuncSymbol &function);
  VarSymbol
  makeVariable(const std::vector<SysYParser::ConstExpContext *> &extents);
  void initializeLocal(const VarSymbol &symbol,
                       const std::vector<int32_t> &values,
                       const std::vector<SysYParser::ExpContext *> &dynamic);
  void zeroFill(ir::Value *base, size_t size);

  struct BlockItems {
    explicit BlockItems(SysYParser::BlockContext *ctx)
        : items(ctx->blockItem()) {}
    std::vector<SysYParser::BlockItemContext *> items;
    size_t index = 0;
  };
  struct IfArm {
    ir::BasicBlock *end;
    ir::BasicBlock *elseBlock;
    SysYParser::StmtContext *elseStmt;
  };
  SysYParser::StmtContext *nextStmt(BlockItems &block);
  void genBlockItems(SysYParser::BlockContext *ctx);
  void emitStmt(SysYParser::StmtContext *ctx);
  SysYParser::StmtContext *resumeStmt();
  ir::BasicBlock *newBlock();
  void branchIfOpen(ir::BasicBlock *target);
  void genCond(SysYParser::CondContext *ctx, ir::BasicBlock *yes,
               ir::BasicBlock *no);

  ir::Value *assignmentAddress(SysYParser::LValContext *lval);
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
  LoopTargets loop_{};
  std::vector<std::variant<BlockItems, IfArm, LoopTargets>> pending_;
};

} // namespace sysy::frontend
