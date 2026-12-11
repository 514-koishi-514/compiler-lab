#include "Type.h"
#include "Value.h"
#include <limits>
#include <sstream>
#include <stdexcept>

namespace sysy::ir {

bool Type::isInt1() const {
  return isInteger() &&
         static_cast<const IntegerType *>(this)->getBitWidth() == 1;
}

bool Type::isInt32() const {
  return isInteger() &&
         static_cast<const IntegerType *>(this)->getBitWidth() == 32;
}

std::ostream &operator<<(std::ostream &os, const Type &type) {
  type.print(os);
  return os;
}

std::string Type::toString() const {
  std::ostringstream os;
  print(os);
  return os.str();
}

void VoidType::print(std::ostream &os) const {
  os << "void";
}

IntegerType::IntegerType(unsigned bitWidth)
    : Type(TypeKind::Integer), bitWidth_(bitWidth) {
  if (bitWidth != 1 && bitWidth != 32)
    throw std::invalid_argument("unsupported integer width");
}

void IntegerType::print(std::ostream &os) const {
  os << "i" << bitWidth_;
}

PointerType::PointerType(Type *pointee)
    : Type(TypeKind::Pointer), pointee_(pointee) {
  if (!pointee || pointee->isVoid())
    throw std::invalid_argument("invalid pointer element type");
}

void PointerType::print(std::ostream &os) const {
  os << *pointee_ << "*";
}

ArrayType::ArrayType(Type *elementType, size_t numElements)
    : Type(TypeKind::Array),
      elementType_(elementType),
      numElements_(numElements) {
  if (!elementType || elementType->isVoid() || elementType->isFunction())
    throw std::invalid_argument("invalid array element type");
}

size_t ArrayType::sizeInBytes() const {
  auto size = elementType_->sizeInBytes();
  if (size && numElements_ > std::numeric_limits<size_t>::max() / size)
    throw std::overflow_error("array size overflow");
  return size * numElements_;
}

void ArrayType::print(std::ostream &os) const {
  os << "[" << numElements_ << " x " << *elementType_ << "]";
}

FunctionType::FunctionType(Type *returnType, std::vector<Type *> paramTypes)
    : Type(TypeKind::Function),
      returnType_(returnType),
      paramTypes_(std::move(paramTypes)) {
  if (!returnType || returnType->isFunction())
    throw std::invalid_argument("invalid return type");
  for (auto *t : paramTypes_)
    if (!t || t->isVoid() || t->isFunction())
      throw std::invalid_argument("invalid parameter type");
}

void FunctionType::print(std::ostream &os) const {
  os << *returnType_ << " (";
  for (size_t i = 0; i < paramTypes_.size(); ++i) {
    if (i)
      os << ", ";
    os << *paramTypes_[i];
  }
  os << ")";
}

IRContext::IRContext() = default;
IRContext::~IRContext() = default;
PointerType *IRContext::getPointerType(Type *t) {
  auto &p = pointers_[t];
  if (!p)
    p = std::make_unique<PointerType>(t);
  return p.get();
}

ArrayType *IRContext::getArrayType(Type *t, size_t n) {
  auto &p = arrays_[t][n];
  if (!p)
    p = std::make_unique<ArrayType>(t, n);
  return p.get();
}

FunctionType *IRContext::getFunctionType(Type *t, std::vector<Type *> params) {
  for (auto &f : functions_)
    if (f->getReturnType() == t && f->getParamTypes() == params)
      return f.get();
  functions_.push_back(std::make_unique<FunctionType>(t, std::move(params)));
  return functions_.back().get();
}

ConstantInt *IRContext::getInt32(int32_t value) {
  auto &c = ints_[value];
  if (!c)
    c = std::make_unique<ConstantInt>(&i32_, value);
  return c.get();
}

ConstantInt *IRContext::getInt1(bool value) {
  auto &c = bools_[value];
  if (!c)
    c = std::make_unique<ConstantInt>(&i1_, value);
  return c.get();
}

} // namespace sysy::ir
