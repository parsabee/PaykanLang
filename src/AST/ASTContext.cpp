// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0

#include "ASTContext.h"
#include "Names.h"

#include <algorithm>
#include <tuple>

namespace paykan {
namespace ast {

ASTContext::~ASTContext() { noteTypeChange(); }

ASTContext::ASTContext()
    : IntTy(nullptr), FloatTy(nullptr), BoolTy(nullptr), CharTy(nullptr),
      VoidTy(nullptr), ObjTy(nullptr), StrTy(nullptr) {
  Pool.reserve(512); // the bootstrap alone makes ~150 nodes
  for (unsigned k = 0; k < BuiltinType::kNumKinds; ++k)
    BuiltinTys[k] = make<BuiltinType>(SourceLocation(), BuiltinType::Kind(k));
  IntTy = BuiltinTys[BuiltinType::Int];
  FloatTy = BuiltinTys[BuiltinType::Float];
  BoolTy = BuiltinTys[BuiltinType::Bool];
  CharTy = BuiltinTys[BuiltinType::Char];
  VoidTy = BuiltinTys[BuiltinType::Void];
  PoisonTy = make<PoisonType>(SourceLocation());
  NoneTy = make<NoneType>(SourceLocation());
  // Every builtin class is allocated before any is populated, so a method
  // signature can name any of them.
  ObjTy = make<ClassType>(SourceLocation(), intern(names::kObj), nullptr);
  StrTy = make<ClassType>(SourceLocation(), intern(names::kString), nullptr);
  // The compiler builtins: Sema rejects any user class, enum, or function
  // that would reuse one of their names, and the lowering dispatches their
  // methods to the C runtime.
  for (ClassType *builtin : {ObjTy, StrTy})
    builtin->setBuiltin();
  buildObjectType();
  buildStringType();
}

// -- Bootstrap of the builtin classes
//
// Their vtables mirror the runtime's (Runtime.h, PAYKAN_SLOT_*): Obj's five
// slots first, then the class's own, in the slot order given there.  The
// methods that only read are marked View, callable through a `view`.

ASTContext::ClassTypeBuilder &ASTContext::ClassTypeBuilder::objectSlots() {
  return addOp(BinaryOpcode::Eq)
      .addOp(BinaryOpcode::Ne)
      .method(names::kMethodDestroy, Ctx.VoidTy) // slot 0
      .method(names::kMethodToString, Ctx.StrTy, {},
              MethodDecl::View) // slot 1
      .method(names::kMethodEquals, Ctx.BoolTy, {Ctx.ObjTy},
              MethodDecl::View) // slot 2
      .method(names::kMethodWalk, Ctx.VoidTy, {},
              MethodDecl::View) // slot 3 (the concurrency prototype)
      .method(names::kMethodParent, Ctx.VoidTy, {},
              MethodDecl::View); // slot 4 (its PIR slot returns a `ptr`)
}

void ASTContext::buildObjectType() {
  ClassTypeBuilder(*this, ObjTy).objectSlots().build();
}

// Str is final; concat mutates self.
void ASTContext::buildStringType() {
  StrTy->setSuperClass(ObjTy);
  StrTy->setFinal();
  ClassTypeBuilder(*this, StrTy)
      .addOp(BinaryOpcode::Add)
      .objectSlots()
      .method(names::kMethodLength, IntTy, {}, MethodDecl::View) // slot 5
      .method(names::kMethodConcat, VoidTy, {StrTy})             // slot 6
      .build();
}

// -- Canonical array and slice types

// One FixedArrayType per (canonical) element type and length.  The parser
// allocates a source-located node for every annotation, but Sema resolves
// each one to the instance returned here, so these types compare by pointer.
FixedArrayType *ASTContext::getFixedArrayType(Type *elemTy, int64_t length,
                                              Qualifier elemQual) {
  auto key = std::make_tuple(elemTy, length, elemQual.code());
  auto it = FixedArrayTypes.find(key);
  if (it != FixedArrayTypes.end())
    return it->second;
  auto *at =
      make<FixedArrayType>(SourceLocation(), elemTy, length, elemQual.form());
  FixedArrayTypes[key] = at;
  return at;
}

// One SliceType per (canonical) element type, as for getFixedArrayType.
SliceType *ASTContext::getSliceType(Type *elemTy, Qualifier elemQual) {
  auto key = std::make_pair(elemTy, elemQual.code());
  auto it = SliceTypes.find(key);
  if (it != SliceTypes.end())
    return it->second;
  auto *st = make<SliceType>(SourceLocation(), elemTy, elemQual.form());
  SliceTypes[key] = st;
  return st;
}

Type *ASTContext::getQualifiedType(Qualifier q, Type *innerTy) {
  if (q.isUnique())
    return innerTy;
  auto key = std::make_pair(q.code(), innerTy);
  auto it = QualifiedTypes.find(key);
  if (it != QualifiedTypes.end())
    return it->second;
  auto *qt = make<QualifiedType>(SourceLocation(), q.form(), innerTy,
                                 /*canonical=*/true);
  QualifiedTypes[key] = qt;
  return qt;
}

// -- Canonical optional types
//
// One OptionalType per (canonical) inner type, as for getFixedArrayType: the
// parser's source-located `T?` nodes are resolved by Sema to the instance
// returned here so that `Node?` in a field, a parameter, and a match subject
// is one node and compares by pointer.
//
OptionalType *ASTContext::getOptionalType(Type *innerTy) {
  auto it = OptionalTypes.find(innerTy);
  if (it != OptionalTypes.end())
    return it->second;
  auto *ot = make<OptionalType>(SourceLocation(), innerTy);
  OptionalTypes[innerTy] = ot;
  return ot;
}

AtomicType *ASTContext::getAtomicType(Type *innerTy) {
  auto it = AtomicTypes.find(innerTy);
  if (it != AtomicTypes.end())
    return it->second;
  // Which cell it is follows from what the `atomic` was written over, and is
  // settled here, once: an array of them where it is an array, one cell of a
  // number otherwise.  Nothing downstream looks inside to tell them apart.
  AtomicType *at = nullptr;
  if (auto *fa = dyn_cast<FixedArrayType>(innerTy))
    at = make<AtomicArrayType>(SourceLocation(), fa);
  else
    at = make<AtomicCellType>(SourceLocation(), innerTy);
  AtomicTypes[innerTy] = at;
  return at;
}

TaskType *ASTContext::getTaskType(Type *innerTy) {
  auto it = TaskTypes.find(innerTy);
  if (it != TaskTypes.end())
    return it->second;
  auto *tt = make<TaskType>(SourceLocation(), innerTy);
  TaskTypes[innerTy] = tt;
  return tt;
}

// -- Canonical tuple types
//
// One TupleType per (canonical) element-type list, as for getFixedArrayType:
// the parser allocates a source-located TupleType for every `(T1, T2)`
// annotation, Sema resolves each to the instance returned here, and nested
// tuples share their inner nodes, so resolved tuple types compare by pointer.
//
namespace {

/// @p quals as forms (Sema's mark dropped), or none when every one is
/// unique (the same canonical type).
std::vector<Qualifier> normalQuals(std::vector<Qualifier> quals) {
  bool any = false;
  for (Qualifier &q : quals) {
    q = q.form();
    any |= !q.isUnique();
  }
  if (!any)
    quals.clear();
  return quals;
}

} // namespace

TupleType *ASTContext::getTupleType(std::vector<Type *> elemTys,
                                    std::vector<Qualifier> elemQuals) {
  elemQuals = normalQuals(std::move(elemQuals));
  if (!elemQuals.empty())
    elemQuals.resize(elemTys.size());
  auto key = std::make_pair(elemTys, qualifierCodes(elemQuals));
  auto it = TupleTypes.find(key);
  if (it != TupleTypes.end())
    return it->second;
  auto *tt = make<TupleType>(SourceLocation(), std::move(elemTys),
                             std::move(elemQuals));
  TupleTypes[std::move(key)] = tt;
  return tt;
}

FunctionType *ASTContext::getFunctionType(std::vector<Type *> paramTys,
                                          std::vector<ParamMode> modes,
                                          Type *retTy,
                                          std::vector<Qualifier> paramQuals,
                                          Qualifier resultQual) {
  // A part's qualifier is the type's only when a caller sees it (#368): the
  // shared forms of a by-value parameter and of the result.  A unique one
  // is the function's own business (its owner writes through it), and a
  // borrow takes the object whatever its form.
  paramQuals.resize(paramTys.size());
  for (size_t i = 0; i < paramQuals.size(); ++i)
    if (paramQuals[i].Form == QualForm::Unique ||
        (i < modes.size() && modes[i] != ParamMode::Value))
      paramQuals[i] = {};
  if (resultQual.Form == QualForm::Unique)
    resultQual = {};
  paramQuals = normalQuals(std::move(paramQuals));
  if (!paramQuals.empty())
    paramQuals.resize(paramTys.size());
  auto key = std::make_tuple(paramTys, modes, retTy, qualifierCodes(paramQuals),
                             resultQual.code());
  auto it = FunctionTypes.find(key);
  if (it != FunctionTypes.end())
    return it->second;
  auto *ft = make<FunctionType>(SourceLocation(), std::move(paramTys),
                                std::move(modes), retTy, std::move(paramQuals),
                                resultQual.form());
  FunctionTypes[std::move(key)] = ft;
  return ft;
}

// -- Error results (docs/language/20-errors.md)

std::vector<Type *>
ASTContext::canonicalMembers(const std::vector<Type *> &members) {
  std::vector<Type *> flat;
  flat.reserve(members.size());
  for (Type *m : members) {
    if (auto *st = dyn_cast<ErrorSetType>(m))
      flat.insert(flat.end(), st->getMembers().begin(), st->getMembers().end());
    else
      flat.push_back(m);
  }
  std::vector<std::pair<std::string, Type *>> named;
  named.reserve(flat.size());
  for (Type *m : flat)
    named.emplace_back(typeName(m), m);
  std::stable_sort(
      named.begin(), named.end(),
      [](const auto &a, const auto &b) { return a.first < b.first; });
  std::vector<Type *> out;
  out.reserve(named.size());
  for (size_t i = 0; i < named.size(); ++i)
    if (i == 0 || named[i].first != named[i - 1].first)
      out.push_back(named[i].second);
  return out;
}

Type *ASTContext::getFallibleType(Type *success, std::vector<Type *> members) {
  members = canonicalMembers(members);
  if (members.empty())
    return success;
  auto key = std::make_pair(success, members);
  auto it = FallibleTypes.find(key);
  if (it != FallibleTypes.end())
    return it->second;
  auto *ft = make<FallibleType>(SourceLocation(), success, std::move(members));
  FallibleTypes[std::move(key)] = ft;
  InternedResultTypes.insert(ft);
  return ft;
}

Type *ASTContext::getErrorSetType(std::vector<Type *> members) {
  members = canonicalMembers(members);
  if (members.empty())
    return nullptr;
  if (members.size() == 1)
    return members.front();
  auto it = ErrorSetTypes.find(members);
  if (it != ErrorSetTypes.end())
    return it->second;
  auto *st = make<ErrorSetType>(SourceLocation(), members);
  ErrorSetTypes[std::move(members)] = st;
  InternedResultTypes.insert(st);
  return st;
}

// -- ClassTypeBuilder

ASTContext::ClassTypeBuilder::ClassTypeBuilder(ASTContext &ctx, ClassType *ty)
    : Ctx(ctx), Ty(ty) {}

ASTContext::ClassTypeBuilder &
ASTContext::ClassTypeBuilder::addOp(BinaryOpcode op) {
  Ty->addBinaryOp(op);
  return *this;
}

ASTContext::ClassTypeBuilder &
ASTContext::ClassTypeBuilder::addOp(UnaryOpcode op) {
  Ty->addUnaryOp(op);
  return *this;
}

ASTContext::ClassTypeBuilder &
ASTContext::ClassTypeBuilder::method(const std::string &name, Type *retTy,
                                     std::vector<Type *> params, uint16_t flags,
                                     ParamModes modes) {
  auto *m = Ctx.make<MethodDecl>(SourceLocation(), Ctx.intern(name), retTy,
                                 std::move(params), flags);
  m->setParamModes(std::move(modes));
  Ty->addMethod(m);
  return *this;
}

ASTContext::ClassTypeBuilder &
ASTContext::ClassTypeBuilder::field(const std::string &name, Type *ty,
                                    bool weak, Qualifier qual) {
  Ty->addField(name, ty, weak, qual);
  return *this;
}

ClassType *ASTContext::ClassTypeBuilder::build() {
  Ctx.registerClassType(Ty);
  return Ty;
}

// -- ASTContext

ASTContext::ClassTypeBuilder ASTContext::buildClassType(const std::string &name,
                                                        ClassType *superClass) {
  auto *ty = make<ClassType>(SourceLocation(), intern(name), superClass);
  return ClassTypeBuilder(*this, ty);
}

BuiltinType *ASTContext::getBuiltinType(BuiltinType::Kind k) const {
  return unsigned(k) < BuiltinType::kNumKinds ? BuiltinTys[k] : VoidTy;
}

void ASTContext::noteClassOrder(ClassType *ct) {
  if (!ClassIndex.emplace(ct, ClassOrder.size()).second)
    return;
  DerivedClasses.clear();
  ClassOrder.push_back(ct);
  if (ClassType *super = ct->getSuperClass())
    DirectSubclasses[super].push_back(ct);
}

bool ASTContext::classBefore(const ClassType *a, const ClassType *b) const {
  // A class placed goes at PlacedAt, ordered by where it is placed; ties,
  // and every other class, go by their places in ClassOrder.
  auto key = [&](const ClassType *c) {
    const size_t index = ClassIndex.at(c);
    auto place = ClassPlaces.find(c);
    if (place == ClassPlaces.end())
      return std::make_tuple(index, size_t(0), size_t(0), index);
    return std::make_tuple(PlacedAt, place->second.getLineStart(),
                           place->second.getColumnStart(), index);
  };
  return key(a) < key(b);
}

std::vector<ClassType *> ASTContext::getClassesInOrder() const {
  // Sorted by their places in ClassOrder (pointers have no order of their
  // own that does not change from run to run).
  std::vector<size_t> places(ClassOrder.size());
  for (size_t i = 0; i < places.size(); ++i)
    places[i] = i;
  std::stable_sort(places.begin(), places.end(), [&](size_t a, size_t b) {
    return classBefore(ClassOrder[a], ClassOrder[b]);
  });
  std::vector<ClassType *> ordered;
  ordered.reserve(places.size());
  for (size_t i : places)
    ordered.push_back(ClassOrder[i]);
  return ordered;
}

std::vector<ClassType *>
ASTContext::getDerivedClasses(const ClassType *ct) const {
  if (auto known = DerivedClasses.find(ct); known != DerivedClasses.end())
    return known->second;
  // Their places in ClassOrder, gathered down the tree and then sorted.
  std::vector<size_t> places;
  std::vector<const ClassType *> todo{ct};
  while (!todo.empty()) {
    const ClassType *c = todo.back();
    todo.pop_back();
    if (auto it = DirectSubclasses.find(c); it != DirectSubclasses.end())
      for (ClassType *d : it->second) {
        places.push_back(ClassIndex.at(d));
        todo.push_back(d);
      }
  }
  std::sort(places.begin(), places.end(), [&](size_t a, size_t b) {
    return classBefore(ClassOrder[a], ClassOrder[b]);
  });
  std::vector<ClassType *> &derived = DerivedClasses[ct];
  derived.reserve(places.size());
  for (size_t i : places)
    derived.push_back(ClassOrder[i]);
  return derived;
}

void ASTContext::orderClasses(const std::vector<ClassType *> &classes) {
  std::vector<size_t> places;
  places.reserve(classes.size());
  for (ClassType *ct : classes)
    places.push_back(ClassIndex.at(ct));
  std::sort(places.begin(), places.end());
  DerivedClasses.clear();
  for (size_t i = 0; i < classes.size(); ++i) {
    ClassOrder[places[i]] = classes[i];
    ClassIndex[classes[i]] = places[i];
  }
}

void ASTContext::setClassSuper(ClassType *ct, ClassType *super) {
  if (ClassType *old = ct->getSuperClass())
    if (auto it = DirectSubclasses.find(old); it != DirectSubclasses.end())
      std::erase(it->second, ct);
  ct->setSuperClass(super);
  if (super && ClassIndex.count(ct))
    DirectSubclasses[super].push_back(ct);
  DerivedClasses.clear();
}

void ASTContext::placeClass(ClassType *ct, SourceLocation at) {
  if (ClassPlaces.empty())
    PlacedAt = ClassIndex.at(ct);
  if (ClassPlaces.emplace(ct, at).second)
    DerivedClasses.clear();
}

void ASTContext::registerClassType(ClassType *ct) {
  ClassTypes[ct->getName()] = ct;
  noteClassOrder(ct);
}

ClassType *ASTContext::preRegisterClassType(const std::string &name,
                                            ClassType *superClass) {
  auto *ty = make<ClassType>(SourceLocation(), intern(name), superClass);
  ClassTypes[name] = ty;
  noteClassOrder(ty);
  return ty;
}

std::string ASTContext::ownTypeName(const std::string &name) const {
  // A name that is qualified already (another module's type, by its hidden
  // qualifier) is no spelling of the module's own.
  if (OwnTypeQualifier.empty() || name.empty() || name.front() == '$')
    return {};
  return OwnTypeQualifier + "::" + name;
}

ClassType *ASTContext::lookupClassType(const std::string &name) const {
  auto it = ClassTypes.find(name);
  if (it != ClassTypes.end())
    return it->second;
  if (std::string own = ownTypeName(name); !own.empty())
    it = ClassTypes.find(own);
  return it != ClassTypes.end() ? it->second : nullptr;
}

EnumType *ASTContext::registerEnumType(const std::string &name,
                                       SourceLocation loc) {
  if (EnumTypes.count(name))
    return nullptr;
  auto *ty = make<EnumType>(loc, intern(name));
  EnumTypes[name] = ty;
  return ty;
}

EnumType *ASTContext::lookupEnumType(const std::string &name) const {
  auto it = EnumTypes.find(name);
  if (it != EnumTypes.end())
    return it->second;
  if (std::string own = ownTypeName(name); !own.empty())
    it = EnumTypes.find(own);
  return it != EnumTypes.end() ? it->second : nullptr;
}

void ASTContext::addClassTypeAlias(const std::string &alias, ClassType *ct) {
  if (ClassTypes.emplace(alias, ct).second) // no-op if already present
    noteClassOrder(ct);
}

StructType *ASTContext::registerStructType(const std::string &name,
                                           SourceLocation loc) {
  if (StructTypes.count(name))
    return nullptr;
  auto *ty = make<StructType>(loc, intern(name));
  StructTypes[name] = ty;
  return ty;
}

StructType *ASTContext::lookupStructType(const std::string &name) const {
  auto it = StructTypes.find(name);
  if (it != StructTypes.end())
    return it->second;
  if (std::string own = ownTypeName(name); !own.empty()) {
    it = StructTypes.find(own);
    // The struct of a variant of the module's own enum, `E::V`, is named
    // `$lib::E.V` (names::variantStructName).
    if (const size_t sep = name.rfind(names::kQualSep);
        it == StructTypes.end() && sep != std::string::npos)
      it = StructTypes.find(names::variantStructName(
          ownTypeName(name.substr(0, sep)),
          name.substr(sep + std::string_view(names::kQualSep).size())));
  }
  return it != StructTypes.end() ? it->second : nullptr;
}

void ASTContext::addStructTypeAlias(const std::string &alias, StructType *st) {
  StructTypes.emplace(alias, st); // no-op if already present
}

void ASTContext::addEnumTypeAlias(const std::string &alias, EnumType *et) {
  EnumTypes.emplace(alias, et); // no-op if already present
}

Type *ASTContext::lookupType(const std::string &name) const {
  BuiltinType::Kind kind;
  if (builtinKindOfName(name, kind))
    return BuiltinTys[kind];
  if (auto *et = lookupEnumType(name))
    return et;
  if (auto *st = lookupStructType(name))
    return st;
  return lookupClassType(name);
}

std::string typeName(Type *ty) {
  if (!ty)
    return "unknown";
  if (auto *bt = dyn_cast<BuiltinType>(ty))
    return builtinKindName(bt->getTypeKind());
  if (auto *ct = dyn_cast<ClassType>(ty))
    return ct->getName();
  if (auto *et = dyn_cast<EnumType>(ty))
    return et->getName();
  // Before TupleType, which a StructType is: a struct goes by its name.
  if (auto *st = dyn_cast<StructType>(ty))
    return st->getName();
  // A function type takes a suffix only in parentheses: `((int) -> int)?`,
  // and so do a result and a set: `(int ! A)?`, `(A | B)?`.
  auto suffixed = [](Type *inner) {
    std::string s = typeName(inner);
    return isa<FunctionType>(inner) || isa<FallibleType>(inner) ||
                   isa<ErrorSetType>(inner)
               ? "(" + s + ")"
               : s;
  };
  auto members = [](const std::vector<Type *> &types) {
    std::string s;
    for (size_t i = 0; i < types.size(); ++i)
      s += (i ? " | " : "") + typeName(types[i]);
    return s;
  };
  // `int ! A | B`, `! E` (no value), and `(int ! A) ! B`, `((int) -> int) !
  // A` for a success that is a result or a function type; a function type's
  // result is not parenthesised: `(int) -> int ! A`.
  if (auto *ft = dyn_cast<FallibleType>(ty)) {
    auto *bt = dyn_cast<BuiltinType>(ft->getSuccessType());
    if (bt && bt->getTypeKind() == BuiltinType::Void)
      return "! " + members(ft->getErrorTypes());
    return suffixed(ft->getSuccessType()) + " ! " +
           members(ft->getErrorTypes());
  }
  if (auto *st = dyn_cast<ErrorSetType>(ty))
    return members(st->getMembers());
  // A part's qualifier (#368) is written before it: `(int, shared Node)`.
  auto qualified = [](const Qualifier &q, Type *part) {
    std::string s = q.spelling();
    return (s.empty() ? s : s + " ") + typeName(part);
  };
  if (auto *fnt = dyn_cast<FunctionType>(ty)) {
    // "(int, view Str) -> bool", as the parser accepts it, so the serialised
    // form round-trips through module export.
    std::string s = "(";
    for (size_t i = 0; i < fnt->getNumParams(); ++i) {
      if (i)
        s += ", ";
      if (fnt->getMode(i) != ParamMode::Value) {
        s += paramModeName(fnt->getMode(i));
        s += " ";
      }
      s += qualified(fnt->getParamQual(i), fnt->getParamType(i));
    }
    return s + ") -> " + qualified(fnt->getResultQual(), fnt->getReturnType());
  }
  // An array's or a slice's elements, in their qualifier (#368): before a
  // primary type, `shared Node[4]`; inside the parentheses of a result,
  // whose value it qualifies, `(shared Node ! E)[]` (#519).
  auto elements = [&](const Qualifier &q, Type *elem) {
    std::string s = q.spelling();
    if (s.empty())
      return suffixed(elem);
    if (isa<FunctionType>(elem) || isa<FallibleType>(elem) ||
        isa<ErrorSetType>(elem))
      return "(" + s + " " + typeName(elem) + ")";
    return s + " " + typeName(elem);
  };
  if (auto *at = dyn_cast<ArrayType>(ty))
    return suffixed(at->getElementType()) + "[]";
  if (auto *ft = dyn_cast<FixedArrayType>(ty)) {
    // An array of arrays is written with its first index's length first, as
    // it is parsed: two `int[3]`s are `int[2][3]`.
    std::string lengths;
    Type *elem = ft;
    Qualifier elemQual;
    for (auto *f = ft; f; f = dyn_cast<FixedArrayType>(f->getElementType())) {
      lengths += "[" +
                 (f->isInferred() ? std::string("_")
                                  : std::to_string(f->getLength())) +
                 "]";
      elem = f->getElementType();
      elemQual = f->getElemQual();
    }
    return elements(elemQual, elem) + lengths;
  }
  if (auto *ot = dyn_cast<OptionalType>(ty))
    return suffixed(ot->getInnerType()) + "?";
  if (auto *at = dyn_cast<AtomicType>(ty))
    return "atomic " + typeName(at->getInnerType());
  if (auto *tt = dyn_cast<TaskType>(ty))
    return tt->getInnerType() ? "future " + typeName(tt->getInnerType())
                              : std::string("future");
  if (auto *qt = dyn_cast<QualifiedType>(ty)) {
    std::string s = qt->getQualifier().spelling();
    if (qt->getInnerType())
      s += std::string(s.empty() ? "" : " ") + typeName(qt->getInnerType());
    return s;
  }
  // A slice is spelled as its parameter's type is, its mode aside.
  if (auto *st = dyn_cast<SliceType>(ty))
    return elements(st->getElemQual(), st->getElementType()) + "[]";
  if (auto *gt = dyn_cast<GenericType>(ty)) {
    // An annotation not resolved yet: `Box<int>`, a bound `Into<int>`.
    std::string s = gt->getName() + "<";
    for (size_t i = 0; i < gt->getNumArgs(); ++i) {
      if (i)
        s += ", ";
      s += typeName(gt->getArgs()[i]);
    }
    return s + ">";
  }
  if (auto *tt = dyn_cast<TupleType>(ty)) {
    // "(int, Str)" — the same spelling the parser accepts, so the serialised
    // form round-trips through module export (SemaImport::resolveExportedType
    // parses it back, nesting and trailing "[]" included).
    std::string s = "(";
    for (size_t i = 0; i < tt->getArity(); ++i) {
      if (i)
        s += ", ";
      s += qualified(tt->getElemQual(i), tt->getElementType(i));
    }
    return s + ")";
  }
  // Never shown for a poisoned binder (its uses are not diagnosed); spelled
  // so that it cannot be mistaken for a source type if it ever is.
  if (isa<PoisonType>(ty))
    return "<error>";
  // A `None` with no optional type yet (ast::NoneType): shown as written.
  if (isa<NoneType>(ty))
    return names::kNoneText;
  return "unknown";
}

} // namespace ast
} // namespace paykan
