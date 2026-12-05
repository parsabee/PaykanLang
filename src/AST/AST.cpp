// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0

#include "AST.h"
#include "ASTClone.h"
#include "Names.h"

#include <algorithm>
#include <unordered_map>

namespace paykan {
namespace ast {

// -- BinaryExpr

const char *BinaryExpr::getOpcodeStr() const {
  switch (Op) {
  case BinaryOpcode::Add:
    return "+";
  case BinaryOpcode::Sub:
    return "-";
  case BinaryOpcode::Mul:
    return "*";
  case BinaryOpcode::Div:
    return "/";
  case BinaryOpcode::Mod:
    return "%";
  case BinaryOpcode::Lt:
    return "<";
  case BinaryOpcode::Gt:
    return ">";
  case BinaryOpcode::Le:
    return "<=";
  case BinaryOpcode::Ge:
    return ">=";
  case BinaryOpcode::Eq:
    return "==";
  case BinaryOpcode::Ne:
    return "!=";
  case BinaryOpcode::And:
    return "and";
  case BinaryOpcode::Or:
    return "or";
  case BinaryOpcode::BitAnd:
    return "&";
  case BinaryOpcode::BitOr:
    return "|";
  case BinaryOpcode::BitXor:
    return "^";
  case BinaryOpcode::Shl:
    return "<<";
  case BinaryOpcode::Shr:
    return ">>";
  case BinaryOpcode::Count:
    break;
  }
  __builtin_unreachable();
}

const char *paramModeName(ParamMode m) {
  switch (m) {
  case ParamMode::View:
    return "view";
  case ParamMode::Inout:
    return "inout";
  case ParamMode::Value:
    break;
  }
  return "";
}

ParamModes paramModes(const std::vector<Param> &params) {
  ParamModes out;
  for (const Param &p : params)
    if (p.Mode != ParamMode::Value) {
      for (const Param &each : params) {
        out.Modes.push_back(each.Mode);
        out.Names.push_back(each.getName());
      }
      break;
    }
  return out;
}

// -- ForStmt

std::optional<int64_t> ForStmt::constantStep() const {
  if (!Step)
    return 1;
  const Expr *e = Step;
  bool negated = false;
  if (const auto *u = dyn_cast<UnaryExpr>(e);
      u && u->getOpcode() == UnaryOpcode::Neg) {
    negated = true;
    e = u->getOperand();
  }
  const auto *lit = dyn_cast<IntegerLiteral>(e);
  if (!lit)
    return std::nullopt;
  // Sema rejects a literal above INT64_MAX in the `int` step
  // (docs/design/bitwise.md), so its negation fits.
  return negated ? -lit->getValue() : lit->getValue();
}

// -- Qualifier

const char *Qualifier::spelling() const {
  switch (Form) {
  case QualForm::Unique:
    return Mutable ? "mutable" : "";
  case QualForm::Shared:
    return Mutable ? "shared mutable" : "shared";
  case QualForm::AtomicShared:
    return "atomic shared";
  case QualForm::Mutex:
    return "mutex";
  }
  return "";
}

// -- UnaryExpr

const char *UnaryExpr::getOpcodeStr() const {
  switch (Op) {
  case UnaryOpcode::Neg:
    return "-";
  case UnaryOpcode::Not:
    return "not";
  case UnaryOpcode::BitNot:
    return "~";
  case UnaryOpcode::Move:
    return "move";
  case UnaryOpcode::Await:
    return "await";
  case UnaryOpcode::Count:
    break;
  }
  __builtin_unreachable();
}

// -- BuiltinType

unsigned BuiltinType::integerBits(Kind k) {
  switch (k) {
  case Int:
  case U64:
    return 64;
  case I32:
  case U32:
    return 32;
  case I16:
  case U16:
    return 16;
  case I8:
  case U8:
    return 8;
  case Float:
  case Bool:
  case Char:
  case Void:
  case F16:
  case F32:
    break;
  }
  return 0;
}

unsigned BuiltinType::floatBits(Kind k) {
  switch (k) {
  case Float:
    return 64;
  case F32:
    return 32;
  case F16:
    return 16;
  case Int:
  case Bool:
  case Char:
  case Void:
  case I8:
  case I16:
  case I32:
  case U8:
  case U16:
  case U32:
  case U64:
    break;
  }
  return 0;
}

const char *builtinKindName(BuiltinType::Kind k) {
  switch (k) {
  case BuiltinType::Int:
    return names::kTypeInt;
  case BuiltinType::Float:
    return names::kTypeFloat;
  case BuiltinType::Bool:
    return names::kTypeBool;
  case BuiltinType::Char:
    return names::kTypeChar;
  case BuiltinType::Void:
    return names::kTypeVoid;
  case BuiltinType::I8:
    return names::kTypeI8;
  case BuiltinType::I16:
    return names::kTypeI16;
  case BuiltinType::I32:
    return names::kTypeI32;
  case BuiltinType::U8:
    return names::kTypeU8;
  case BuiltinType::U16:
    return names::kTypeU16;
  case BuiltinType::U32:
    return names::kTypeU32;
  case BuiltinType::U64:
    return names::kTypeUnsigned;
  case BuiltinType::F16:
    return names::kTypeF16;
  case BuiltinType::F32:
    return names::kTypeF32;
  }
  return names::kTypeVoid;
}

bool builtinKindOfName(std::string_view name, BuiltinType::Kind &kind) {
  static const struct {
    const char *Name;
    BuiltinType::Kind Kind;
  } kNames[] = {
      {names::kTypeInt, BuiltinType::Int},
      {names::kTypeI64, BuiltinType::Int},
      {names::kTypeFloat, BuiltinType::Float},
      {names::kTypeF64, BuiltinType::Float},
      {names::kTypeBool, BuiltinType::Bool},
      {names::kTypeChar, BuiltinType::Char},
      {names::kTypeVoid, BuiltinType::Void},
      {names::kTypeI8, BuiltinType::I8},
      {names::kTypeI16, BuiltinType::I16},
      {names::kTypeI32, BuiltinType::I32},
      {names::kTypeU8, BuiltinType::U8},
      {names::kTypeU16, BuiltinType::U16},
      {names::kTypeU32, BuiltinType::U32},
      {names::kTypeU64, BuiltinType::U64},
      {names::kTypeUnsigned, BuiltinType::U64},
      {names::kTypeF16, BuiltinType::F16},
      {names::kTypeF32, BuiltinType::F32},
  };
  for (const auto &entry : kNames)
    if (name == entry.Name) {
      kind = entry.Kind;
      return true;
    }
  return false;
}

bool strParseKind(std::string_view method, BuiltinType::Kind &kind) {
  for (const names::StrParseMethod &m : names::kStrParseMethods)
    if (method == m.Method)
      return builtinKindOfName(m.Target, kind);
  return false;
}

const char *strParseMethod(BuiltinType::Kind kind) {
  for (const names::StrParseMethod &m : names::kStrParseMethods)
    if (BuiltinType::Kind k = BuiltinType::Void;
        builtinKindOfName(m.Target, k) && k == kind)
      return m.Method;
  return nullptr;
}

void BuiltinType::initOps() {
  switch (TypeKind) {
  case U8:
  case U16:
  case U32:
  case U64:
    // An unsigned type has no negation; otherwise the integer operators,
    // and the bitwise ones, which only the unsigned types have
    // (docs/design/bitwise.md).
    addBinaryOp(BinaryOpcode::Add);
    addBinaryOp(BinaryOpcode::Sub);
    addBinaryOp(BinaryOpcode::Mul);
    addBinaryOp(BinaryOpcode::Div);
    addBinaryOp(BinaryOpcode::Mod);
    addBinaryOp(BinaryOpcode::Lt);
    addBinaryOp(BinaryOpcode::Gt);
    addBinaryOp(BinaryOpcode::Le);
    addBinaryOp(BinaryOpcode::Ge);
    addBinaryOp(BinaryOpcode::Eq);
    addBinaryOp(BinaryOpcode::Ne);
    addUnaryOp(UnaryOpcode::BitNot);
    addBinaryOp(BinaryOpcode::BitAnd);
    addBinaryOp(BinaryOpcode::BitOr);
    addBinaryOp(BinaryOpcode::BitXor);
    addBinaryOp(BinaryOpcode::Shl);
    addBinaryOp(BinaryOpcode::Shr);
    break;
  case Int:
  case Float:
  case I8:
  case I16:
  case I32:
  case F16:
  case F32:
    addUnaryOp(UnaryOpcode::Neg);
    addBinaryOp(BinaryOpcode::Add);
    addBinaryOp(BinaryOpcode::Sub);
    addBinaryOp(BinaryOpcode::Mul);
    addBinaryOp(BinaryOpcode::Div);
    addBinaryOp(BinaryOpcode::Mod);
    addBinaryOp(BinaryOpcode::Lt);
    addBinaryOp(BinaryOpcode::Gt);
    addBinaryOp(BinaryOpcode::Le);
    addBinaryOp(BinaryOpcode::Ge);
    addBinaryOp(BinaryOpcode::Eq);
    addBinaryOp(BinaryOpcode::Ne);
    break;
  case Bool:
    addUnaryOp(UnaryOpcode::Not);
    addBinaryOp(BinaryOpcode::Eq);
    addBinaryOp(BinaryOpcode::Ne);
    addBinaryOp(BinaryOpcode::And);
    addBinaryOp(BinaryOpcode::Or);
    break;
  case Char:
    addBinaryOp(BinaryOpcode::Eq);
    addBinaryOp(BinaryOpcode::Ne);
    addBinaryOp(BinaryOpcode::Lt);
    addBinaryOp(BinaryOpcode::Gt);
    addBinaryOp(BinaryOpcode::Le);
    addBinaryOp(BinaryOpcode::Ge);
    break;
  case Void:
    break;
  }
}

// -- ClassType

void ClassType::addMethod(MethodDecl *m) {
  // __init__ is a static constructor helper — it has no vtable slot.
  if (m->getName() == names::kMethodInit) {
    InitMethod = m;
    return;
  }
  // Nor has __deinit__: the generated `destroy` calls it.
  if (m->getName() == names::kMethodDeinit) {
    DeinitMethod = m;
    return;
  }
  if (m->isImpl()) {
    ImplMethods.push_back(m);
    return;
  }
  // Check if this overrides an existing slot.
  auto it = VTableIndex.find(m->getName());
  if (it != VTableIndex.end()) {
    VTable[it->second] = m; // override, slot index unchanged
    return;
  }
  // New slot.
  VTableIndex[m->getName()] = static_cast<int>(VTable.size());
  VTable.push_back(m);
}

void ClassType::updateAbstract() { Abstract = !pureSlots().empty(); }

std::vector<const MethodDecl *> ClassType::pureSlots() const {
  std::vector<const MethodDecl *> out;
  for (const MethodDecl *m : VTable)
    if (m->isPure())
      out.push_back(m);
  return out;
}

const ClassType *ClassType::pureSlotOwner(const std::string &name) const {
  const ClassType *owner = this;
  for (const ClassType *super = SuperClass; super;
       super = super->getSuperClass()) {
    const int slot = super->getVTableIndex(name);
    if (slot < 0 || !super->getVTable()[slot]->isPure())
      break;
    owner = super;
  }
  return owner;
}

int ClassType::getVTableIndex(const std::string &name) const {
  auto it = VTableIndex.find(name);
  return it != VTableIndex.end() ? it->second : -1;
}

MethodDecl *ClassType::findMethod(const std::string &name) const {
  // __init__ lives outside the vtable.
  if (name == names::kMethodInit)
    return InitMethod; // nullptr if not declared in this class
  if (name == names::kMethodDeinit)
    return DeinitMethod; // the class's own, like it
  auto it = VTableIndex.find(name);
  if (it != VTableIndex.end())
    return VTable[it->second];
  for (auto *m : ImplMethods)
    if (m->getName() == name)
      return m;
  // Walk up the inheritance chain.
  if (SuperClass)
    return SuperClass->findMethod(name);
  return nullptr;
}

ClassType *ClassType::implOwner(const std::string &name) {
  for (ClassType *c = this; c; c = c->SuperClass)
    for (auto *m : c->ImplMethods)
      if (m->getName() == name)
        return c;
  return nullptr;
}

bool ClassType::isSubtypeOf(const ClassType *other) const {
  if (this == other)
    return true;
  return SuperClass ? SuperClass->isSubtypeOf(other) : false;
}

// -- StructType

void StructType::addMethod(MethodDecl *m) {
  if (m->getName() == names::kMethodInit) {
    InitMethod = m;
    return;
  }
  if (m->getName() == names::kMethodDeinit) {
    DeinitMethod = m;
    return;
  }
  ImplMethods.push_back(m);
}

MethodDecl *StructType::findMethod(const std::string &name) const {
  if (name == names::kMethodInit)
    return InitMethod;
  if (name == names::kMethodDeinit)
    return DeinitMethod;
  for (auto *m : ImplMethods)
    if (m->getName() == name)
      return m;
  return nullptr;
}

// -- ASTCloner

Type *ASTCloner::named(Type *ty, const std::string &name) {
  std::string spelled = Names ? Names->type(name) : name;
  if (!Foreign && spelled == name)
    return ty;
  return Ctx.make<ClassType>(ty->getLocation(), in(spelled), nullptr);
}

void ASTCloner::recordTypeArgs(WrittenTypeArgMap &out,
                               const std::vector<const std::string *> &params,
                               const std::string &copy) {
  if (params.size() > 64)
    return;
  Written = &out;
  WrittenParams = params;
  WrittenCopy = &in(copy);
}

uint64_t ASTCloner::paramsNamed(const Type *ty) const {
  // As cloneType substitutes them.
  if (!ty)
    return 0;
  if (const auto *ct = dyn_cast<ClassType>(ty)) {
    for (size_t i = 0; i < WrittenParams.size(); ++i)
      if (*WrittenParams[i] == ct->getName())
        return uint64_t{1} << i;
    return 0;
  }
  if (const auto *at = dyn_cast<ArrayType>(ty))
    return paramsNamed(at->getElementType());
  if (const auto *ft = dyn_cast<FixedArrayType>(ty))
    return paramsNamed(ft->getElementType());
  if (const auto *ot = dyn_cast<OptionalType>(ty))
    return paramsNamed(ot->getInnerType());
  if (const auto *at = dyn_cast<AtomicType>(ty))
    return paramsNamed(at->getInnerType());
  if (const auto *tt = dyn_cast<TaskType>(ty))
    return paramsNamed(tt->getInnerType());
  if (const auto *qt = dyn_cast<QualifiedType>(ty))
    return qt->getInnerType() ? paramsNamed(qt->getInnerType()) : 0;
  uint64_t named = 0;
  if (const auto *gt = dyn_cast<GenericType>(ty)) {
    for (const Type *a : gt->getArgs())
      named |= paramsNamed(a);
  } else if (isa<StructType>(ty)) {
    return 0; // named, not built from its fields
  } else if (const auto *tt = dyn_cast<TupleType>(ty)) {
    for (const Type *e : tt->getElementTypes())
      named |= paramsNamed(e);
  } else if (const auto *fnt = dyn_cast<FunctionType>(ty)) {
    for (const Type *p : fnt->getParamTypes())
      named |= paramsNamed(p);
    named |= paramsNamed(fnt->getReturnType());
  } else if (const auto *ft = dyn_cast<FallibleType>(ty)) {
    named |= paramsNamed(ft->getSuccessType());
    for (const Type *e : ft->getErrorTypes())
      named |= paramsNamed(e);
  }
  return named;
}

namespace {
/// Whether the annotation @p ty names `Self`: in a generic class's method,
/// the class with its type parameters (`Box<T>`).
bool namesSelf(const Type *ty) {
  if (!ty)
    return false;
  if (const auto *ct = dyn_cast<ClassType>(ty))
    return ct->getName() == names::kSelfType;
  if (const auto *at = dyn_cast<ArrayType>(ty))
    return namesSelf(at->getElementType());
  if (const auto *ft = dyn_cast<FixedArrayType>(ty))
    return namesSelf(ft->getElementType());
  if (const auto *ot = dyn_cast<OptionalType>(ty))
    return namesSelf(ot->getInnerType());
  if (const auto *at = dyn_cast<AtomicType>(ty))
    return namesSelf(at->getInnerType());
  if (const auto *tt = dyn_cast<TaskType>(ty))
    return namesSelf(tt->getInnerType());
  if (const auto *qt = dyn_cast<QualifiedType>(ty))
    return namesSelf(qt->getInnerType());
  if (const auto *gt = dyn_cast<GenericType>(ty))
    return std::any_of(gt->getArgs().begin(), gt->getArgs().end(), namesSelf);
  if (isa<StructType>(ty))
    return false; // named, not built from its fields
  if (const auto *tt = dyn_cast<TupleType>(ty))
    return std::any_of(tt->getElementTypes().begin(),
                       tt->getElementTypes().end(), namesSelf);
  if (const auto *fnt = dyn_cast<FunctionType>(ty))
    return namesSelf(fnt->getReturnType()) ||
           std::any_of(fnt->getParamTypes().begin(), fnt->getParamTypes().end(),
                       namesSelf);
  if (const auto *ft = dyn_cast<FallibleType>(ty))
    return namesSelf(ft->getSuccessType()) ||
           std::any_of(ft->getErrorTypes().begin(), ft->getErrorTypes().end(),
                       namesSelf);
  return false;
}
} // namespace

const std::string *ASTCloner::headParam(const Type *ty) {
  if (const auto *qt = ty ? dyn_cast<QualifiedType>(ty) : nullptr)
    ty = qt->getInnerType();
  if (const auto *ot = ty ? dyn_cast<OptionalType>(ty) : nullptr)
    ty = ot->getInnerType();
  const auto *ct = ty ? dyn_cast<ClassType>(ty) : nullptr;
  return ct && Subst.count(ct->getName()) ? &in(ct->getName()) : nullptr;
}

WrittenDecl ASTCloner::describe(const Type *ty) {
  WrittenDecl w;
  w.Head = headParam(ty);
  const Type *bare = ty;
  if (const auto *qt = bare ? dyn_cast<QualifiedType>(bare) : nullptr)
    bare = qt->getInnerType();
  if (const auto *tt = bare ? dyn_cast<TupleType>(bare) : nullptr) {
    for (const Type *e : tt->getElementTypes()) {
      w.Parts.push_back(describe(e));
      w.NamesParam = w.NamesParam || w.Parts.back().NamesParam;
    }
    return w;
  }
  const Type *element = nullptr;
  if (const auto *at = bare ? dyn_cast<ArrayType>(bare) : nullptr)
    element = at->getElementType();
  else if (const auto *ft = bare ? dyn_cast<FixedArrayType>(bare) : nullptr)
    element = ft->getElementType();
  if (element) {
    w.Parts.push_back(describe(element));
    w.Array = true;
    w.NamesParam = w.Parts.back().NamesParam;
    return w;
  }
  // `Self` names the class's parameters too.
  w.NamesParam = namesParam(ty) || namesSelf(ty);
  return w;
}

namespace {
/// Keep in @p w, what the original of a copy of a copy writes (its
/// parameters' arguments are in the copy's types now), what @p here, the
/// copy's annotation, writes with this substitution's parameters.  Parts
/// only where the original writes them: a type parameter's argument has
/// none.
void keepWritten(WrittenDecl &w, const WrittenDecl &here) {
  w.NamesParam = w.NamesParam || here.NamesParam;
  if (!w.Head)
    w.Head = here.Head;
  if (w.Array == here.Array && w.Parts.size() == here.Parts.size())
    for (size_t i = 0; i < w.Parts.size(); ++i)
      keepWritten(w.Parts[i], here.Parts[i]);
}
} // namespace

void ASTCloner::noteDecl(const void *copy, const void *orig, const Type *ty) {
  // A declaration with no annotation takes its type elsewhere.
  if (!Decls || !ty)
    return;
  auto it = Decls->find(orig);
  if (it == Decls->end() && Subst.empty())
    return;
  WrittenDecl here = describe(ty);
  if (it == Decls->end()) {
    (*Decls)[copy] = std::move(here);
    return;
  }
  WrittenDecl w = it->second;
  keepWritten(w, here);
  (*Decls)[copy] = std::move(w);
}

void ASTCloner::noteCallArgs(const void *copy, const void *orig,
                             const std::vector<Type *> &args,
                             const std::vector<Type *> &owner) {
  if (!Decls || (args.empty() && owner.empty()))
    return;
  auto it = Decls->find(orig);
  if (it == Decls->end() && Subst.empty())
    return;
  WrittenDecl here;
  for (const Type *a : args) {
    here.Parts.push_back(describe(a));
    here.NamesParam = here.NamesParam || here.Parts.back().NamesParam;
  }
  for (const Type *a : owner)
    here.NamesParam = here.NamesParam || describe(a).NamesParam;
  if (it == Decls->end()) {
    (*Decls)[copy] = std::move(here);
    return;
  }
  WrittenDecl w = it->second;
  keepWritten(w, here);
  (*Decls)[copy] = std::move(w);
}

void ASTCloner::noteTypeArgs(const ASTNode *node,
                             const std::vector<Type *> &args, bool owner) {
  if (!Written || args.empty())
    return;
  std::vector<uint64_t> params;
  params.reserve(args.size());
  for (const Type *a : args)
    params.push_back(paramsNamed(a));
  // A GenericType that names none is shared by every copy (cloneType),
  // and names none in each: the first copy's entry stands.
  auto it = Written->try_emplace(node, WrittenTypeArgs{WrittenCopy, {}, {}});
  std::vector<uint64_t> &slot =
      owner ? it.first->second.OwnerParams : it.first->second.Params;
  if (slot.empty())
    slot = std::move(params);
}

bool ASTCloner::namesParam(const Type *ty) const {
  if (!ty || Subst.empty())
    return false;
  if (const auto *ct = dyn_cast<ClassType>(ty))
    return Subst.count(ct->getName()) != 0;
  if (const auto *at = dyn_cast<ArrayType>(ty))
    return namesParam(at->getElementType());
  if (const auto *ft = dyn_cast<FixedArrayType>(ty))
    return namesParam(ft->getElementType());
  if (const auto *ot = dyn_cast<OptionalType>(ty))
    return namesParam(ot->getInnerType());
  if (const auto *at = dyn_cast<AtomicType>(ty))
    return namesParam(at->getInnerType());
  if (const auto *tt = dyn_cast<TaskType>(ty))
    return namesParam(tt->getInnerType());
  if (const auto *qt = dyn_cast<QualifiedType>(ty))
    return namesParam(qt->getInnerType());
  if (const auto *gt = dyn_cast<GenericType>(ty))
    return std::any_of(gt->getArgs().begin(), gt->getArgs().end(),
                       [&](const Type *a) { return namesParam(a); });
  if (isa<StructType>(ty))
    return false; // named, not built from its fields
  if (const auto *tt = dyn_cast<TupleType>(ty))
    return std::any_of(tt->getElementTypes().begin(),
                       tt->getElementTypes().end(),
                       [&](const Type *e) { return namesParam(e); });
  if (const auto *fnt = dyn_cast<FunctionType>(ty))
    return namesParam(fnt->getReturnType()) ||
           std::any_of(fnt->getParamTypes().begin(), fnt->getParamTypes().end(),
                       [&](const Type *p) { return namesParam(p); });
  if (const auto *ft = dyn_cast<FallibleType>(ty))
    return namesParam(ft->getSuccessType()) ||
           std::any_of(ft->getErrorTypes().begin(), ft->getErrorTypes().end(),
                       [&](const Type *e) { return namesParam(e); });
  return false;
}

Type *ASTCloner::cloneType(Type *ty) {
  if (!ty)
    return nullptr;
  if (auto *ct = dyn_cast<ClassType>(ty)) {
    auto it = Subst.find(ct->getName());
    return it != Subst.end() ? it->second : named(ty, ct->getName());
  }
  if (auto *et = dyn_cast<EnumType>(ty))
    return named(ty, et->getName());
  // Before TupleType, which a StructType is: a struct is named, never
  // rebuilt from its fields.
  if (auto *st = dyn_cast<StructType>(ty))
    return named(ty, st->getName());
  if (auto *bt = dyn_cast<BuiltinType>(ty))
    return Foreign ? Ctx.getBuiltinType(bt->getTypeKind()) : ty;
  if (auto *at = dyn_cast<ArrayType>(ty)) {
    Type *elem = cloneType(at->getElementType());
    if (elem == at->getElementType() && !Foreign)
      return ty;
    return Ctx.make<ArrayType>(at->getLocation(), elem);
  }
  if (auto *ft = dyn_cast<FixedArrayType>(ty)) {
    Type *elem = cloneType(ft->getElementType());
    if (elem == ft->getElementType() && !Foreign)
      return ty;
    return Ctx.make<FixedArrayType>(ft->getLocation(), elem, ft->getLength(),
                                    ft->getElemQual());
  }
  if (auto *gt = dyn_cast<GenericType>(ty)) {
    std::string name = Names ? Names->generic(gt->getName()) : gt->getName();
    bool changed = Foreign || name != gt->getName();
    std::vector<Type *> args;
    args.reserve(gt->getNumArgs());
    for (auto *a : gt->getArgs()) {
      Type *c = cloneType(a);
      changed |= c != a;
      args.push_back(c);
    }
    Type *copy = changed ? Ctx.make<GenericType>(gt->getLocation(), in(name),
                                                 std::move(args))
                         : ty;
    noteTypeArgs(copy, gt->getArgs());
    return copy;
  }
  if (auto *at = dyn_cast<AtomicType>(ty)) {
    Type *inner = cloneType(at->getInnerType());
    if (inner == at->getInnerType() && !Foreign)
      return ty;
    return Ctx.make<AtomicType>(at->getLocation(), inner);
  }
  if (auto *tt = dyn_cast<TaskType>(ty)) {
    Type *inner = cloneType(tt->getInnerType());
    if (inner == tt->getInnerType() && !Foreign)
      return ty;
    return Ctx.make<TaskType>(tt->getLocation(), inner);
  }
  if (auto *qt = dyn_cast<QualifiedType>(ty)) {
    Type *inner = qt->getInnerType() ? cloneType(qt->getInnerType()) : nullptr;
    // `mutable T` (or `mutable T?`) of a type argument that is a value is that
    // value: a template's `mutable` joins T's own form, as its `T?` does T's
    // None (docs/design/concurrency.md, "Generics and Copyable"), and a
    // value's storage is rewritten by assignment, so it has no writes to add
    // (a written `mutable int` is still an error).  Only `mutable` joins so:
    // `shared` on a value stays an error.
    const Type *written = qt->getInnerType();
    if (const auto *ot = written ? dyn_cast<OptionalType>(written) : nullptr)
      written = ot->getInnerType();
    if (const auto *param = written ? dyn_cast<ClassType>(written) : nullptr;
        param && Subst.count(param->getName()) &&
        qt->getQualifier() == Qualifier{QualForm::Unique, true} && inner &&
        !isRefType(inner) && !isa<AtomicType>(inner) &&
        !isa<QualifiedType>(inner))
      return inner;
    return Ctx.make<QualifiedType>(qt->getLocation(), qt->getQualifier(),
                                   inner);
  }
  if (auto *ot = dyn_cast<OptionalType>(ty)) {
    Type *inner = cloneType(ot->getInnerType());
    // `T?` of a type argument that is an optional already is that optional:
    // a template's `T?` adds a None only where T has none (a written `X??`
    // is still an error).
    // So is a qualified one (#368): `T?` of `shared Node?` is `shared Node?`.
    const auto *qualInner = dyn_cast<QualifiedType>(inner);
    if (auto *param = dyn_cast<ClassType>(ot->getInnerType());
        param && Subst.count(param->getName()) &&
        (isa<OptionalType>(inner) ||
         (qualInner && qualInner->getInnerType() &&
          isa<OptionalType>(qualInner->getInnerType()))))
      return inner;
    if (inner == ot->getInnerType() && !Foreign)
      return ty;
    return Ctx.make<OptionalType>(ot->getLocation(), inner);
  }
  if (auto *tt = dyn_cast<TupleType>(ty)) {
    bool changed = Foreign;
    std::vector<Type *> elems;
    elems.reserve(tt->getArity());
    for (auto *el : tt->getElementTypes()) {
      Type *c = cloneType(el);
      changed |= c != el;
      elems.push_back(c);
    }
    if (!changed)
      return ty;
    return Ctx.make<TupleType>(tt->getLocation(), std::move(elems),
                               tt->getElemQuals());
  }
  if (auto *fnt = dyn_cast<FunctionType>(ty)) {
    bool changed = Foreign;
    std::vector<Type *> params;
    params.reserve(fnt->getNumParams());
    for (auto *p : fnt->getParamTypes()) {
      Type *c = cloneType(p);
      changed |= c != p;
      params.push_back(c);
    }
    Type *ret = cloneType(fnt->getReturnType());
    changed |= ret != fnt->getReturnType();
    if (!changed)
      return ty;
    return Ctx.make<FunctionType>(fnt->getLocation(), std::move(params),
                                  fnt->getModes(), ret, fnt->getParamQuals(),
                                  fnt->getResultQual());
  }
  if (auto *ft = dyn_cast<FallibleType>(ty)) {
    // `T ! E` keeps its shape: the copy of a result written with `!` is one
    // written with `!` (its success and its set with the arguments put in,
    // nothing merged), whatever the arguments are; Sema canonicalises it.
    Type *success = cloneType(ft->getSuccessType());
    bool changed = Foreign || success != ft->getSuccessType();
    std::vector<Type *> errors;
    std::vector<const std::string *> params = ft->getParamMembers();
    errors.reserve(ft->getNumErrors());
    for (auto *e : ft->getErrorTypes()) {
      Type *c = cloneType(e);
      changed |= c != e;
      errors.push_back(c);
      // A member naming a type parameter: remembered, for Sema (a set
      // cannot name one yet).
      if (const auto *ct = dyn_cast<ClassType>(e);
          ct && Subst.count(ct->getName()))
        params.push_back(&in(ct->getName()));
    }
    if (!changed)
      return ty;
    auto *copy =
        Ctx.make<FallibleType>(ft->getLocation(), success, std::move(errors));
    for (const std::string *p : params)
      copy->addParamMember(&in(*p));
    // A success the template wrote with a type parameter: the instance's
    // is the argument's (a `match` arm's side reads it).
    copy->setSuccessWithParam(ft->successWithParam() ||
                              namesParam(ft->getSuccessType()));
    return copy;
  }
  if (auto *st = dyn_cast<ErrorSetType>(ty)) {
    bool changed = Foreign;
    std::vector<Type *> members;
    members.reserve(st->getMembers().size());
    for (auto *m : st->getMembers()) {
      Type *c = cloneType(m);
      changed |= c != m;
      members.push_back(c);
    }
    if (!changed)
      return ty;
    return Ctx.make<ErrorSetType>(st->getLocation(), std::move(members));
  }
  // Nothing else is written in a template.
  return ty;
}

Expr *ASTCloner::cloneLink(Expr *link, Expr *operand) {
  auto loc = link->getLocation();
  auto cloneArgs = [&](const std::vector<Expr *> &args) {
    std::vector<Expr *> out;
    out.reserve(args.size());
    for (auto *a : args)
      out.push_back(cloneExpr(a));
    return out;
  };
  switch (link->getKind()) {
  case ASTNode::NK_BinaryExpr: {
    auto *b = cast<BinaryExpr>(link);
    return Ctx.make<BinaryExpr>(loc, b->getOpcode(), operand,
                                cloneExpr(b->getRHS()));
  }
  case ASTNode::NK_MethodCallExpr: {
    auto *m = cast<MethodCallExpr>(link);
    std::vector<Type *> typeArgs;
    for (auto *t : m->getTypeArgs())
      typeArgs.push_back(cloneType(t));
    auto *copy = Ctx.make<MethodCallExpr>(loc, operand, in(m->getMethodName()),
                                          cloneArgs(m->getArguments()),
                                          std::move(typeArgs));
    noteTypeArgs(copy, m->getTypeArgs());
    return copy;
  }
  case ASTNode::NK_MemberAccessExpr:
    return Ctx.make<MemberAccessExpr>(
        loc, operand, in(cast<MemberAccessExpr>(link)->getFieldName()));
  case ASTNode::NK_SubscriptExpr:
    return Ctx.make<SubscriptExpr>(
        loc, operand, cloneExpr(cast<SubscriptExpr>(link)->getIndex()));
  case ASTNode::NK_TupleIndexExpr:
    return Ctx.make<TupleIndexExpr>(loc, operand,
                                    cast<TupleIndexExpr>(link)->getIndex());
  case ASTNode::NK_CallValueExpr:
    return Ctx.make<CallValueExpr>(
        loc, operand, cloneArgs(cast<CallValueExpr>(link)->getArguments()));
  default:
    break;
  }
  assert(false && "ASTCloner::cloneLink: not a link of a chain");
  return nullptr;
}

Expr *ASTCloner::cloneExpr(Expr *e) {
  if (!e)
    return nullptr;
  if (chainOperand(e)) {
    std::vector<Expr *> links;
    Expr *x = e;
    for (; chainOperand(x); x = chainOperand(x))
      links.push_back(x);
    Expr *copy = cloneExpr(x);
    for (auto it = links.rbegin(); it != links.rend(); ++it)
      copy = cloneLink(*it, copy);
    return copy;
  }
  auto loc = e->getLocation();
  switch (e->getKind()) {
  case ASTNode::NK_IntegerLiteral: {
    const auto *lit = cast<IntegerLiteral>(e);
    return Ctx.make<IntegerLiteral>(loc, lit->getValue(),
                                    lit->isAboveInt64Max());
  }
  case ASTNode::NK_FloatLiteral:
    return Ctx.make<FloatLiteral>(loc, cast<FloatLiteral>(e)->getValue());
  case ASTNode::NK_BoolLiteral:
    return Ctx.make<BoolLiteral>(loc, cast<BoolLiteral>(e)->getValue());
  case ASTNode::NK_CharLiteral:
    return Ctx.make<CharLiteral>(loc, cast<CharLiteral>(e)->getValue());
  case ASTNode::NK_NoneLiteral:
    return Ctx.make<NoneLiteral>(loc);
  case ASTNode::NK_StringLiteral:
    return Ctx.make<StringLiteral>(loc, cast<StringLiteral>(e)->getValue());
  case ASTNode::NK_UnaryExpr: {
    auto *u = cast<UnaryExpr>(e);
    return Ctx.make<UnaryExpr>(loc, u->getOpcode(), cloneExpr(u->getOperand()));
  }
  case ASTNode::NK_TryExpr:
    return Ctx.make<TryExpr>(loc, cloneExpr(cast<TryExpr>(e)->getOperand()));
  case ASTNode::NK_Identifier:
    return Ctx.make<Identifier>(loc, in(cast<Identifier>(e)->getName()));
  case ASTNode::NK_CallExpr: {
    auto *c = cast<CallExpr>(e);
    std::vector<Expr *> args;
    for (auto *a : c->getArguments())
      args.push_back(cloneExpr(a));
    std::vector<Type *> typeArgs, ownerArgs;
    for (auto *t : c->getTypeArgs())
      typeArgs.push_back(cloneType(t));
    for (auto *t : c->getOwnerTypeArgs())
      ownerArgs.push_back(cloneType(t));
    const std::string &callee = c->getCalleeName();
    auto *copy = Ctx.make<CallExpr>(
        loc, in(Names ? Names->callee(callee) : callee), std::move(args),
        std::move(typeArgs), std::move(ownerArgs));
    noteTypeArgs(copy, c->getTypeArgs());
    noteTypeArgs(copy, c->getOwnerTypeArgs(), /*owner=*/true);
    noteCallArgs(copy, c, c->getTypeArgs(), c->getOwnerTypeArgs());
    return copy;
  }
  case ASTNode::NK_TernaryExpr: {
    auto *t = cast<TernaryExpr>(e);
    return Ctx.make<TernaryExpr>(loc, cloneExpr(t->getCondition()),
                                 cloneExpr(t->getTrueExpr()),
                                 cloneExpr(t->getFalseExpr()));
  }
  case ASTNode::NK_ArrayLiteralExpr: {
    auto *a = cast<ArrayLiteralExpr>(e);
    std::vector<Expr *> elems;
    for (auto *el : a->getElements())
      elems.push_back(cloneExpr(el));
    return Ctx.make<ArrayLiteralExpr>(loc, std::move(elems),
                                      a->getRepeatCount());
  }
  case ASTNode::NK_EnumValueExpr: {
    auto *ev = cast<EnumValueExpr>(e);
    const std::string &en = ev->getEnumName();
    // A generic enum's (`Option<int>::Nothing`) is named as a template is.
    std::vector<Type *> typeArgs;
    for (auto *t : ev->getTypeArgs())
      typeArgs.push_back(cloneType(t));
    const std::string spelled = !Names              ? en
                                : ev->hasTypeArgs() ? Names->generic(en)
                                                    : Names->type(en);
    auto *copy = Ctx.make<EnumValueExpr>(
        loc, in(spelled), in(ev->getVariantName()), std::move(typeArgs));
    noteTypeArgs(copy, ev->getTypeArgs());
    return copy;
  }
  case ASTNode::NK_TupleLiteralExpr: {
    auto *t = cast<TupleLiteralExpr>(e);
    std::vector<Expr *> elems;
    for (auto *el : t->getElements())
      elems.push_back(cloneExpr(el));
    return Ctx.make<TupleLiteralExpr>(loc, std::move(elems));
  }
  case ASTNode::NK_LambdaExpr: {
    // The copy has no captures: Sema records them when it checks the copy.
    auto *l = cast<LambdaExpr>(e);
    std::vector<Param> params;
    for (const Param &p : l->getParams())
      params.push_back(Param{&in(p.getName()), cloneType(p.ParamType), p.Mode,
                             p.Qual, p.Loc});
    auto *copy = Ctx.make<LambdaExpr>(loc, std::move(params),
                                      cloneType(l->getReturnType()),
                                      cloneCompound(l->getBody()));
    copy->setInferredResult(l->hasInferredResult());
    for (size_t i = 0; i < l->getParams().size(); ++i)
      noteDecl(&copy->getParams()[i], &l->getParams()[i],
               l->getParams()[i].ParamType);
    if (l->getReturnType())
      noteDecl(copy, l, l->getReturnType());
    return copy;
  }
  default:
    break;
  }
  assert(false && "ASTCloner::cloneExpr: unhandled expression kind");
  return nullptr;
}

CompoundStmt *ASTCloner::cloneCompound(CompoundStmt *cs) {
  if (!cs)
    return nullptr;
  auto *out = Ctx.make<CompoundStmt>(cs->getLocation());
  for (auto *s : cs->getStatements())
    out->addStatement(cloneStmt(s));
  return out;
}

Stmt *ASTCloner::cloneStmt(Stmt *s) {
  if (!s)
    return nullptr;
  auto loc = s->getLocation();
  switch (s->getKind()) {
  case ASTNode::NK_CompoundStmt:
    return cloneCompound(cast<CompoundStmt>(s));
  case ASTNode::NK_ReturnStmt:
    return Ctx.make<ReturnStmt>(
        loc, cloneExpr(cast<ReturnStmt>(s)->getReturnValue()));
  case ASTNode::NK_RaiseStmt:
    return Ctx.make<RaiseStmt>(loc, cloneExpr(cast<RaiseStmt>(s)->getError()));
  case ASTNode::NK_AssignStmt: {
    auto *a = cast<AssignStmt>(s);
    auto *lhs = Ctx.make<Identifier>(a->getLHS()->getLocation(),
                                     in(a->getLHS()->getName()));
    return Ctx.make<AssignStmt>(loc, lhs, cloneExpr(a->getValue()));
  }
  case ASTNode::NK_DeclStmt: {
    auto *d = cast<DeclStmt>(s);
    auto *vd = cast<VarDecl>(d->getDecl());
    auto *nvd = Ctx.make<VarDecl>(vd->getLocation(), in(vd->getName()),
                                  cloneType(vd->getType()),
                                  cloneExpr(vd->getInitExpr()));
    nvd->setLet(vd->isLet());
    nvd->setWeak(vd->isWeak());
    nvd->setMode(vd->getMode());
    nvd->setQualifier(vd->getQualifier());
    if (vd->getType())
      noteDecl(nvd, vd, vd->getType());
    return Ctx.make<DeclStmt>(loc, nvd);
  }
  case ASTNode::NK_ExprStmt:
    return Ctx.make<ExprStmt>(loc, cloneExpr(cast<ExprStmt>(s)->getExpr()));
  case ASTNode::NK_IfStmt: {
    auto *i = cast<IfStmt>(s);
    return Ctx.make<IfStmt>(loc, cloneExpr(i->getCondition()),
                            cloneStmt(i->getThenBranch()),
                            cloneStmt(i->getElseBranch()));
  }
  case ASTNode::NK_WhileStmt: {
    auto *w = cast<WhileStmt>(s);
    return Ctx.make<WhileStmt>(loc, cloneExpr(w->getCondition()),
                               cloneStmt(w->getBody()));
  }
  case ASTNode::NK_LockStmt: {
    auto *l = cast<LockStmt>(s);
    VarDecl *b = l->getBinding();
    auto *nb =
        Ctx.make<VarDecl>(b->getLocation(), in(b->getName()), nullptr, nullptr);
    nb->setMode(b->getMode());
    return Ctx.make<LockStmt>(loc, cloneExpr(l->getCell()), nb,
                              cast<CompoundStmt>(cloneStmt(l->getBody())));
  }
  case ASTNode::NK_ForStmt: {
    auto *f = cast<ForStmt>(s);
    VarDecl *v = f->getVar();
    auto *nv = Ctx.make<VarDecl>(v->getLocation(), in(v->getName()),
                                 cloneType(v->getType()), nullptr);
    auto *copy = Ctx.make<ForStmt>(
        loc, nv, cloneExpr(f->getStart()), cloneExpr(f->getEnd()),
        cloneExpr(f->getStep()), f->isInclusive(), cloneStmt(f->getBody()));
    // A template's `parallel for` is one in each instance.
    copy->setParallel(f->isParallel());
    return copy;
  }
  case ASTNode::NK_BreakStmt:
    return Ctx.make<BreakStmt>(loc);
  case ASTNode::NK_ContinueStmt:
    return Ctx.make<ContinueStmt>(loc);
  case ASTNode::NK_MemberAssignStmt: {
    auto *m = cast<MemberAssignStmt>(s);
    return Ctx.make<MemberAssignStmt>(loc, cloneExpr(m->getReceiver()),
                                      in(m->getFieldName()),
                                      cloneExpr(m->getValue()));
  }
  case ASTNode::NK_MatchStmt: {
    auto *m = cast<MatchStmt>(s);
    std::vector<MatchArm *> arms;
    for (auto *arm : m->getArms()) {
      auto *body = cloneCompound(arm->getBody());
      if (arm->isLiteral())
        arms.push_back(
            Ctx.make<MatchArm>(arm->getLocation(), in(arm->getBinding()),
                               cloneExpr(arm->getLiteralPattern()), body));
      else {
        Type *armTy = cloneType(arm->getArmType());
        Type *bindTy = arm->getBindType() != arm->getArmType()
                           ? cloneType(arm->getBindType())
                           : nullptr;
        // An arm naming a type parameter whose argument is an optional `X?`
        // is the arm on `X`, the present case, as a `T?` of it is `X?`
        // itself: `v: T` unwraps a `T?` whatever T is, and binds a T.
        if (auto *param = dyn_cast<ClassType>(arm->getArmType());
            param && Subst.count(param->getName())) {
          if (auto *ot = dyn_cast<OptionalType>(armTy)) {
            bindTy = armTy;
            armTy = ot->getInnerType();
          } else if (auto *qt = dyn_cast<QualifiedType>(armTy);
                     qt && qt->getInnerType()) {
            // A qualified one (#368): the arm is on the qualified `X`.
            if (auto *qo = dyn_cast<OptionalType>(qt->getInnerType())) {
              bindTy = armTy;
              armTy =
                  Ctx.getQualifiedType(qt->getQualifier(), qo->getInnerType());
            }
          }
        }
        arms.push_back(Ctx.make<MatchArm>(arm->getLocation(),
                                          in(arm->getBinding()), armTy, body));
        arms.back()->setBindType(bindTy);
        arms.back()->setErrorMark(arm->hasErrorMark());
        // Whether the template wrote the arm with a type parameter: its side
        // where the instance makes its type both the value and an error.
        arms.back()->setWrittenWithParam(arm->writtenWithParam() ||
                                         namesParam(arm->getArmType()));
        // And what its binding's annotation writes, as a declaration's.
        noteDecl(arms.back(), arm, arm->getArmType());
      }
      arms.back()->setMode(arm->getMode());
    }
    return Ctx.make<MatchStmt>(loc, cloneExpr(m->getSubject()),
                               std::move(arms));
  }
  case ASTNode::NK_SubscriptAssignStmt: {
    auto *sa = cast<SubscriptAssignStmt>(s);
    return Ctx.make<SubscriptAssignStmt>(loc, cloneExpr(sa->getArray()),
                                         cloneExpr(sa->getIndex()),
                                         cloneExpr(sa->getValue()));
  }
  case ASTNode::NK_DestructureStmt: {
    auto *d = cast<DestructureStmt>(s);
    std::vector<DestructureStmt::Target> targets;
    targets.reserve(d->getNumTargets());
    for (const auto &t : d->getTargets())
      targets.push_back({&in(t.getName()), cloneType(t.DeclType), t.Loc});
    return Ctx.make<DestructureStmt>(loc, std::move(targets),
                                     cloneExpr(d->getValue()));
  }
  default:
    break;
  }
  assert(false && "ASTCloner::cloneStmt: unhandled statement kind");
  return nullptr;
}

FuncDecl *ASTCloner::cloneFuncDecl(FuncDecl *fn, const std::string &newName) {
  std::vector<Param> params;
  params.reserve(fn->getParams().size());
  for (auto &p : fn->getParams())
    params.push_back(
        Param{&in(p.getName()), cloneType(p.ParamType), p.Mode, p.Qual, p.Loc});
  auto *clone = Ctx.make<FuncDecl>(
      fn->getLocation(), in(newName), std::move(params),
      cloneType(fn->getReturnType()), cloneCompound(fn->getBody()));
  clone->setView(fn->isView());
  clone->setShared(fn->isShared());
  clone->setStatic(fn->isStatic());
  clone->setAsync(fn->isAsync());
  clone->setModulePrivateInit(fn->isModulePrivateInit());
  clone->setResultMode(fn->getResultMode());
  clone->setInferredResult(fn->hasInferredResult());
  clone->setDerivedClone(fn->isDerivedClone());
  if (fn->isNative())
    clone->setNativeSymbol(in(fn->getNativeSymbol()));
  for (size_t i = 0; i < fn->getParams().size(); ++i)
    noteDecl(&clone->getParams()[i], &fn->getParams()[i],
             fn->getParams()[i].ParamType);
  return clone;
}

ClassDecl *ASTCloner::cloneClassDecl(ClassDecl *cd,
                                     const std::string &newName) {
  std::vector<VarDecl *> fields;
  for (auto *f : cd->getFields()) {
    fields.push_back(Ctx.make<VarDecl>(f->getLocation(), in(f->getName()),
                                       cloneType(f->getType()), nullptr));
    fields.back()->setWeak(f->isWeak());
    noteDecl(fields.back(), f, f->getType());
  }
  std::vector<FuncDecl *> methods;
  for (auto *m : cd->getMethods())
    methods.push_back(cloneFuncDecl(m, m->getName()));
  const std::string &super = cd->getSuperClassName();
  auto *copy = Ctx.make<ClassDecl>(
      cd->getLocation(), in(newName),
      in(Names && !super.empty() ? Names->type(super) : super),
      std::move(fields), std::move(methods));
  copy->setFinal(cd->isFinal());
  return copy;
}

StructDecl *ASTCloner::cloneStructDecl(StructDecl *sd,
                                       const std::string &newName) {
  std::vector<VarDecl *> fields;
  for (auto *f : sd->getFields()) {
    fields.push_back(Ctx.make<VarDecl>(f->getLocation(), in(f->getName()),
                                       cloneType(f->getType()), nullptr));
    noteDecl(fields.back(), f, f->getType());
  }
  auto *out =
      Ctx.make<StructDecl>(sd->getLocation(), in(newName), std::move(fields));
  for (auto *m : sd->getMethods())
    out->addMethod(cloneFuncDecl(m, m->getName()));
  return out;
}

StructDecl *ASTCloner::cloneTemplate(StructDecl *sd) {
  StructDecl *copy = cloneStructDecl(sd, sd->getName());
  std::vector<const std::string *> params;
  for (auto *p : sd->getTypeParams())
    params.push_back(&in(*p));
  auto *out = Ctx.make<StructDecl>(copy->getLocation(), copy->getName(),
                                   copy->getFields(), std::move(params));
  for (auto *m : copy->getMethods())
    out->addMethod(m);
  out->setTypeParamBounds(cloneBounds(sd->getTypeParamBounds()));
  out->setTraits(cloneTraits(sd->getTraits()));
  return out;
}

EnumDecl *ASTCloner::cloneEnumDecl(EnumDecl *ed, const std::string &newName) {
  std::vector<const std::string *> variants;
  std::vector<std::vector<VarDecl *>> payloads;
  for (size_t i = 0; i < ed->getNumVariants(); ++i) {
    variants.push_back(&in(*ed->getVariants()[i]));
    std::vector<VarDecl *> fields;
    for (auto *f : ed->getPayload(i))
      fields.push_back(Ctx.make<VarDecl>(f->getLocation(), in(f->getName()),
                                         cloneType(f->getType()), nullptr));
    payloads.push_back(std::move(fields));
  }
  return Ctx.make<EnumDecl>(ed->getLocation(), in(newName), std::move(variants),
                            std::move(payloads));
}

EnumDecl *ASTCloner::cloneTemplate(EnumDecl *ed) {
  EnumDecl *copy = cloneEnumDecl(ed, ed->getName());
  std::vector<const std::string *> params;
  for (auto *p : ed->getTypeParams())
    params.push_back(&in(*p));
  std::vector<std::vector<VarDecl *>> payloads;
  payloads.reserve(copy->getNumVariants());
  for (size_t i = 0; i < copy->getNumVariants(); ++i)
    payloads.push_back(copy->getPayload(i));
  auto *out = Ctx.make<EnumDecl>(copy->getLocation(), copy->getName(),
                                 copy->getVariants(), std::move(payloads),
                                 std::move(params));
  out->setTypeParamBounds(cloneBounds(ed->getTypeParamBounds()));
  out->setTraits(cloneTraits(ed->getTraits()));
  return out;
}

ImplDecl *ASTCloner::cloneImplDecl(ImplDecl *im, const std::string &newTypeName,
                                   bool keepGeneric) {
  std::vector<FuncDecl *> methods;
  for (auto *m : im->getMethods()) {
    if (m->getTypeParams().empty())
      methods.push_back(cloneFuncDecl(m, m->getName()));
    else if (keepGeneric)
      methods.push_back(cloneTemplate(m));
  }
  auto *out = Ctx.make<ImplDecl>(im->getLocation(), in(newTypeName),
                                 std::move(methods), cloneType(im->getTrait()));
  out->setTypeParamBounds(cloneBounds(im->getTypeParamBounds()));
  out->setNegative(im->isNegative());
  out->setListEntry(im->isListEntry());
  return out;
}

ImplDecl *ASTCloner::cloneTemplate(ImplDecl *im) {
  ImplDecl *copy = cloneImplDecl(im, im->getTypeName(), /*keepGeneric=*/true);
  std::vector<const std::string *> params;
  for (auto *p : im->getTypeParams())
    params.push_back(&in(*p));
  auto *out = Ctx.make<ImplDecl>(copy->getLocation(), copy->getTypeName(),
                                 copy->getMethods(), copy->getTrait(),
                                 std::move(params));
  out->setTypeParamBounds(copy->getTypeParamBounds());
  out->setNegative(copy->isNegative());
  out->setListEntry(copy->isListEntry());
  return out;
}

FuncDecl *ASTCloner::cloneTemplate(FuncDecl *fn) {
  FuncDecl *copy = cloneFuncDecl(fn, fn->getName());
  std::vector<const std::string *> params;
  for (auto *p : fn->getTypeParams())
    params.push_back(&in(*p));
  auto *out = Ctx.make<FuncDecl>(copy->getLocation(), copy->getName(),
                                 copy->getParams(), copy->getReturnType(),
                                 copy->getBody(), std::move(params));
  out->setView(copy->isView());
  out->setShared(copy->isShared());
  out->setStatic(copy->isStatic());
  out->setAsync(copy->isAsync());
  out->setModulePrivateInit(copy->isModulePrivateInit());
  out->setResultMode(copy->getResultMode());
  out->setInferredResult(copy->hasInferredResult());
  out->setDerivedClone(copy->isDerivedClone());
  out->setTypeParamBounds(cloneBounds(fn->getTypeParamBounds()));
  if (copy->isNative())
    out->setNativeSymbol(copy->getNativeSymbol());
  return out;
}

ClassDecl *ASTCloner::cloneTemplate(ClassDecl *cd) {
  ClassDecl *copy = cloneClassDecl(cd, cd->getName());
  std::vector<const std::string *> params;
  for (auto *p : cd->getTypeParams())
    params.push_back(&in(*p));
  auto *out = Ctx.make<ClassDecl>(copy->getLocation(), copy->getName(),
                                  copy->getSuperClassName(), copy->getFields(),
                                  copy->getMethods(), std::move(params));
  out->setTypeParamBounds(cloneBounds(cd->getTypeParamBounds()));
  out->setTraits(cloneTraits(cd->getTraits()));
  return out;
}

std::vector<Type *> ASTCloner::cloneTraits(const std::vector<Type *> &traits) {
  std::vector<Type *> out;
  out.reserve(traits.size());
  for (Type *t : traits)
    out.push_back(cloneType(t));
  return out;
}

TypeParamBounds ASTCloner::cloneBounds(const TypeParamBounds &bounds) {
  TypeParamBounds out;
  for (const auto &traits : bounds) {
    auto &cloned = out.emplace_back();
    for (Type *t : traits)
      cloned.push_back(cloneType(t));
  }
  return out;
}

} // namespace ast
} // namespace paykan

namespace paykan {
namespace ast {

// -- `is` lists

const std::vector<Type *> &traitListOf(const Decl *d) {
  static const std::vector<Type *> kNone;
  if (const auto *cd = dyn_cast<ClassDecl>(d))
    return cd->getTraits();
  if (const auto *sd = dyn_cast<StructDecl>(d))
    return sd->getTraits();
  if (const auto *ed = dyn_cast<EnumDecl>(d))
    return ed->getTraits();
  return kNone;
}

std::string traitSpelling(ASTContext &ctx, Type *t,
                          const std::vector<const std::string *> &params) {
  // Each type parameter by its position, `#1`, which no name spells.
  std::unordered_map<std::string, Type *> subst;
  for (size_t i = 0; i < params.size(); ++i)
    subst[*params[i]] = ctx.make<ClassType>(
        t->getLocation(), ctx.intern("#" + std::to_string(i + 1)), nullptr);
  return typeName(ASTCloner(ctx, std::move(subst)).cloneType(t));
}

std::vector<bool>
repeatedEntries(ASTContext &ctx, const std::vector<Type *> &list,
                const std::vector<const std::string *> &params) {
  std::vector<bool> out;
  out.reserve(list.size());
  std::unordered_set<std::string> seen;
  for (Type *t : list)
    out.push_back(!seen.insert(traitSpelling(ctx, t, params)).second);
  return out;
}

namespace {

std::string arityAndSpelling(size_t arity, const std::string &spelling) {
  return std::to_string(arity) + " " + spelling;
}

} // namespace

TraitBlockIndex::TraitBlockIndex(ASTContext &ctx,
                                 const std::vector<ImplDecl *> &impls) {
  for (const ImplDecl *im : impls) {
    if (!im->getTrait() || im->isNegative() || im->isListEntry())
      continue;
    const bool bounded = std::any_of(
        im->getTypeParamBounds().begin(), im->getTypeParamBounds().end(),
        [](const auto &bs) { return !bs.empty(); });
    bool &any = Blocks[im->getTypeName()][arityAndSpelling(
        im->getTypeParams().size(),
        traitSpelling(ctx, im->getTrait(), im->getTypeParams()))];
    any = any || bounded;
  }
}

bool TraitBlockIndex::declares(const std::string &name, size_t arity,
                               const std::string &spelling,
                               bool boundedOnly) const {
  auto of = Blocks.find(name);
  if (of == Blocks.end())
    return false;
  auto it = of->second.find(arityAndSpelling(arity, spelling));
  return it != of->second.end() && (!boundedOnly || it->second);
}

std::vector<ImplDecl *> listImpls(ASTContext &ctx,
                                  const std::vector<ImplDecl *> &impls,
                                  const std::vector<const Decl *> &decls) {
  auto before = [](SourceLocation a, SourceLocation b) {
    return std::pair(a.getLineStart(), a.getColumnStart()) <
           std::pair(b.getLineStart(), b.getColumnStart());
  };
  // The declarations with a list, by where they are written; one without a
  // position after them, in the order given.
  std::vector<size_t> byPosition;
  for (size_t i = 0; i < decls.size(); ++i)
    if (!traitListOf(decls[i]).empty())
      byPosition.push_back(i);
  std::stable_sort(byPosition.begin(), byPosition.end(),
                   [&](size_t i, size_t j) {
                     const SourceLocation a = decls[i]->getLocation();
                     const SourceLocation b = decls[j]->getLocation();
                     if (a.isValid() != b.isValid())
                       return a.isValid();
                     return a.isValid() && before(a, b);
                   });
  std::vector<const Decl *> order;
  order.reserve(byPosition.size());
  for (size_t i : byPosition)
    order.push_back(decls[i]);
  const TraitBlockIndex blocks(ctx, impls);
  auto blocksOf = [&](const Decl *d, std::vector<ImplDecl *> &out) {
    const std::string *name = nullptr;
    const std::vector<const std::string *> *params = nullptr;
    if (const auto *cd = dyn_cast<ClassDecl>(d)) {
      name = &cd->getName();
      params = &cd->getTypeParams();
    } else if (const auto *sd = dyn_cast<StructDecl>(d)) {
      name = &sd->getName();
      params = &sd->getTypeParams();
    } else {
      return; // an enum has no blocks
    }
    // An `impl ... for` block of the type, bounded or not (Sema reports a
    // bounded one: the entry would declare the trait for every instance).
    const std::vector<Type *> &list = traitListOf(d);
    const std::vector<bool> repeated = repeatedEntries(ctx, list, *params);
    for (size_t i = 0; i < list.size(); ++i) {
      if (repeated[i] ||
          blocks.declares(*name, params->size(),
                          traitSpelling(ctx, list[i], *params), false))
        continue;
      auto *im =
          ctx.make<ImplDecl>(list[i]->getLocation(), *name,
                             std::vector<FuncDecl *>{}, list[i], *params);
      im->setListEntry(true);
      out.push_back(im);
    }
  };
  std::vector<ImplDecl *> out;
  size_t next = 0;
  auto flushBefore = [&](const ImplDecl *im) {
    for (; next < order.size(); ++next) {
      const SourceLocation at = order[next]->getLocation();
      if (!at.isValid() || !before(at, im->getLocation()))
        return;
      blocksOf(order[next], out);
    }
  };
  for (ImplDecl *im : impls) {
    if (im->isListEntry())
      continue; // made again here
    if (im->getLocation().isValid())
      flushBefore(im);
    out.push_back(im);
  }
  for (; next < order.size(); ++next)
    blocksOf(order[next], out);
  return out;
}

} // namespace ast
} // namespace paykan
