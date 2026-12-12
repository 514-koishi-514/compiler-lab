#pragma once

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace sysy::ir {

class ConstantInt;

enum class TypeKind { Void, Integer, Pointer, Array, Function };

// Interpret an i32 bit pattern without an out-of-range unsigned-to-signed
// conversion, which is implementation-defined in C++17.
constexpr int32_t signedI32(uint32_t bits) {
  if (bits <= INT32_MAX)
    return static_cast<int32_t>(bits);
  return -1 - static_cast<int32_t>(UINT32_MAX - bits);
}

// IR types describe the target layout even when the compiler runs on a
// 64-bit host. Size queries use bytes in that layout.
class Type {
public:
  virtual ~Type() = default;
  TypeKind getKind() const { return kind_; }
  bool isVoid() const { return kind_ == TypeKind::Void; }
  bool isInteger() const { return kind_ == TypeKind::Integer; }
  bool isPointer() const { return kind_ == TypeKind::Pointer; }
  bool isArray() const { return kind_ == TypeKind::Array; }
  bool isFunction() const { return kind_ == TypeKind::Function; }
  bool isInt1() const;
  bool isInt32() const;

  virtual void print(std::ostream &os) const = 0;
  std::string toString() const;
  virtual size_t sizeInBytes() const { return 0; }
  // Immediate array extent. Scalar objects count as one element.
  virtual size_t getNumElements() const { return sizeInBytes() != 0; }

protected:
  explicit Type(TypeKind kind) : kind_(kind) {}

private:
  TypeKind kind_;
};

std::ostream &operator<<(std::ostream &os, const Type &type);

class VoidType final : public Type {
public:
  VoidType() : Type(TypeKind::Void) {}
  void print(std::ostream &os) const override;
};

class IntegerType final : public Type {
public:
  explicit IntegerType(unsigned bitWidth);
  unsigned getBitWidth() const { return bitWidth_; }
  size_t sizeInBytes() const override { return (bitWidth_ + 7) / 8; }
  void print(std::ostream &os) const override;

private:
  unsigned bitWidth_;
};

// LLVM 14 loads, stores and GEPs carry the pointee type in the pointer.
class PointerType final : public Type {
public:
  explicit PointerType(Type *pointee);
  Type *getPointeeType() const { return pointee_; }
  size_t sizeInBytes() const override { return 4; }
  void print(std::ostream &os) const override;

private:
  Type *pointee_;
};

class ArrayType final : public Type {
public:
  ArrayType(Type *elementType, size_t numElements);
  Type *getElementType() const { return elementType_; }
  size_t getNumElements() const override { return numElements_; }
  size_t sizeInBytes() const override;
  void print(std::ostream &os) const override;

private:
  Type *elementType_;
  size_t numElements_;
};

class FunctionType final : public Type {
public:
  FunctionType(Type *returnType, std::vector<Type *> paramTypes);
  Type *getReturnType() const { return returnType_; }
  const std::vector<Type *> &getParamTypes() const { return paramTypes_; }
  void print(std::ostream &os) const override;

private:
  Type *returnType_;
  std::vector<Type *> paramTypes_;
};

// Intern types and integer constants for the module's lifetime. Type checks
// can then compare identities even for nested arrays and function signatures.
class IRContext {
public:
  IRContext();
  ~IRContext();
  IRContext(const IRContext &) = delete;
  IRContext &operator=(const IRContext &) = delete;

  VoidType *getVoidType() { return &void_; }
  IntegerType *getInt1Type() { return &i1_; }
  IntegerType *getInt32Type() { return &i32_; }
  PointerType *getPointerType(Type *pointee);
  ArrayType *getArrayType(Type *elementType, size_t numElements);
  FunctionType *getFunctionType(Type *returnType,
                                std::vector<Type *> paramTypes);
  ConstantInt *getInt32(int32_t value);
  ConstantInt *getInt1(bool value);

private:
  using ArraysByExtent = std::unordered_map<size_t, std::unique_ptr<ArrayType>>;

  VoidType void_;
  IntegerType i1_{1};
  IntegerType i32_{32};
  std::unordered_map<Type *, std::unique_ptr<PointerType>> pointers_;
  std::unordered_map<Type *, ArraysByExtent> arrays_;
  std::vector<std::unique_ptr<FunctionType>> functions_;
  std::unordered_map<int32_t, std::unique_ptr<ConstantInt>> ints_;
  std::unique_ptr<ConstantInt> bools_[2];
};

} // namespace sysy::ir
