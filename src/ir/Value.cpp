#include "Value.h"
#include <cassert>
#include <sstream>
#include <stdexcept>

namespace sysy::ir {

Value::Value(Type *type, std::string name)
    : type_(type), name_(std::move(name)) {
  if (!type)
    throw std::invalid_argument("value requires a type");
}

Value::~Value() {
  assert(users_.empty());
}

std::string Value::getOperandName() const {
  return "%" + getName();
}

std::ostream &operator<<(std::ostream &os, const Value &v) {
  return os << *v.getType() << " " << v.getOperandName();
}

void Value::addUse(User *user) {
  users_.insert(user);
}

void Value::removeUse(User *user) {
  auto it = users_.find(user);
  assert(it != users_.end());
  users_.erase(it);
}

void Value::replaceAllUsesWith(Value *newVal) {
  if (!newVal || newVal->getType() != getType())
    throw std::invalid_argument("replacement type mismatch");
  if (newVal == this)
    return;
  if (dynamic_cast<Constant *>(this) && !dynamic_cast<Constant *>(newVal)) {
    for (auto *user : users_)
      if (dynamic_cast<Constant *>(user) ||
          dynamic_cast<GlobalVariable *>(user))
        throw std::invalid_argument("initializer requires a constant");
  }
  while (!users_.empty()) {
    auto *user = *users_.begin();
    for (size_t i = 0; i < user->getNumOperands(); ++i)
      if (user->getOperand(i) == this)
        user->setOperand(i, newVal);
  }
}

User::~User() {
  dropAllReferences();
}

void User::setOperand(size_t i, Value *v) {
  auto &old = operands_.at(i);
  if (!v || v->getType() != old->getType())
    throw std::invalid_argument("operand type mismatch");
  if ((dynamic_cast<Constant *>(this) ||
       dynamic_cast<GlobalVariable *>(this)) &&
      !dynamic_cast<Constant *>(v))
    throw std::invalid_argument("initializer requires a constant");
  if (v != old) {
    v->addUse(this);
    old->removeUse(this);
    old = v;
  }
}

void User::addOperand(Value *v) {
  if (!v)
    throw std::invalid_argument("null operand");
  operands_.push_back(v);
  try {
    v->addUse(this);
  } catch (...) {
    operands_.pop_back();
    throw;
  }
}

void User::eraseOperand(size_t i) {
  operands_.at(i)->removeUse(this);
  operands_.erase(operands_.begin() + i);
}

void User::dropAllReferences() {
  for (auto *v : operands_)
    v->removeUse(this);
  operands_.clear();
}

ConstantInt::ConstantInt(IntegerType *type, int32_t value)
    : Constant(type), value_(value) {
  if (type->isInt1() && value != 0 && value != 1)
    throw std::invalid_argument("invalid i1 literal");
}

std::string ConstantInt::getOperandName() const {
  return std::to_string(value_);
}

ConstantZero::ConstantZero(Type *type) : Constant(type) {
  if (type->isFunction() || type->isVoid())
    throw std::invalid_argument("invalid zero type");
}

std::string ConstantZero::getOperandName() const {
  if (getType()->isInteger())
    return "0";
  if (getType()->isPointer())
    return "null";
  return "zeroinitializer";
}

ConstantArray::ConstantArray(ArrayType *type,
                             const std::vector<Constant *> &elements)
    : Constant(type) {
  if (elements.size() != type->getNumElements())
    throw std::invalid_argument("array initializer length mismatch");
  for (auto *e : elements) {
    if (!e || e->getType() != type->getElementType())
      throw std::invalid_argument("array initializer element mismatch");
    addOperand(e);
  }
}

bool ConstantArray::isZero() const {
  for (size_t i = 0; i < getNumElements(); ++i)
    if (!getElement(i)->isZero())
      return false;
  return true;
}

std::string ConstantArray::getOperandName() const {
  std::ostringstream os;
  os << "[";
  for (size_t i = 0; i < getNumElements(); ++i) {
    if (i)
      os << ", ";
    os << *getElement(i);
  }
  os << "]";
  return os.str();
}

Argument::Argument(Type *type, Function *parent, size_t argNo)
    : Value(type, "arg" + std::to_string(argNo)),
      parent_(parent),
      argNo_(argNo) {}
GlobalVariable::GlobalVariable(IRContext &ctx, std::string name,
                               Type *valueType, bool isConst,
                               Constant *initializer)
    : User(ctx.getPointerType(valueType), std::move(name)), isConst_(isConst) {
  if (!initializer || initializer->getType() != valueType)
    throw std::invalid_argument("global initializer type mismatch");
  addOperand(initializer);
}

std::string GlobalVariable::getOperandName() const {
  return "@" + getName();
}

void GlobalVariable::print(std::ostream &os) const {
  os << getOperandName() << " = " << (isConst_ ? "constant " : "global ")
     << *getInitializer() << ", align 4\n";
}

} // namespace sysy::ir
