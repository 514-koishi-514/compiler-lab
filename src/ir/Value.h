#pragma once

#include "Type.h"
#include <unordered_set>

namespace sysy::ir {

class Function;
class User;
class Value {
public:
  Value(Type *type, std::string name = "");
  virtual ~Value();
  Value(const Value &) = delete;
  Value &operator=(const Value &) = delete;
  Type *getType() const { return type_; }
  const std::string &getName() const { return name_; }
  virtual std::string getOperandName() const;
  void addUse(User *user);
  void removeUse(User *user);
  void replaceAllUsesWith(Value *newVal);
  bool hasUses() const { return !users_.empty(); }
  const std::unordered_multiset<User *> &getUsers() const { return users_; }

private:
  Type *type_;
  std::string name_;
  // One entry per operand occurrence, including repeated uses by a user.
  std::unordered_multiset<User *> users_;
};

// Writes a typed operand, including its type exactly once.
std::ostream &operator<<(std::ostream &os, const Value &value);
class User : public Value {
public:
  using Value::Value;
  ~User() override;
  size_t getNumOperands() const { return operands_.size(); }
  Value *getOperand(size_t idx) const { return operands_.at(idx); }
  const std::vector<Value *> &getOperands() const { return operands_; }
  void setOperand(size_t idx, Value *v);
  void addOperand(Value *v);
  void dropAllReferences();

protected:
  void eraseOperand(size_t idx);

private:
  std::vector<Value *> operands_;
};

class Constant : public User {
public:
  using User::User;
  virtual bool isZero() const = 0;
};

class ConstantInt final : public Constant {
public:
  ConstantInt(IntegerType *type, int32_t value);
  int32_t getValue() const { return value_; }
  bool isZero() const override { return value_ == 0; }
  std::string getOperandName() const override;

private:
  int32_t value_;
};

class ConstantZero final : public Constant {
public:
  explicit ConstantZero(Type *type);
  bool isZero() const override { return true; }
  std::string getOperandName() const override;
};

class ConstantArray final : public Constant {
public:
  ConstantArray(ArrayType *type, const std::vector<Constant *> &elements);
  size_t getNumElements() const { return getNumOperands(); }
  Constant *getElement(size_t i) const {
    return static_cast<Constant *>(getOperand(i));
  }
  bool isZero() const override;
  std::string getOperandName() const override;
};

class Argument final : public Value {
public:
  Argument(Type *type, Function *parent, size_t argNo);
  Function *getParent() const { return parent_; }
  size_t getArgNo() const { return argNo_; }

private:
  Function *parent_;
  size_t argNo_;
};

class GlobalVariable final : public User {
public:
  GlobalVariable(IRContext &ctx, std::string name, Type *valueType,
                 bool isConst, Constant *initializer);
  bool isConst() const { return isConst_; }
  Type *getValueType() const {
    return static_cast<PointerType *>(getType())->getPointeeType();
  }
  Constant *getInitializer() const {
    return static_cast<Constant *>(getOperand(0));
  }
  bool isZeroInitialized() const { return getInitializer()->isZero(); }
  std::string getOperandName() const override;
  void print(std::ostream &os) const;

private:
  bool isConst_;
};

} // namespace sysy::ir
