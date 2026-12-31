// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// Centralized string constants for the Paykan compiler.

#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace paykan {
namespace names {

// -- Paykan-level built-in names (visible to user code)

inline constexpr const char *kLen = "len";
inline constexpr const char *kMain = "main"; ///< the program's entry point
/// How an absent optional prints, and how `None` is written.
inline constexpr const char *kNoneText = "None";

// Built-in class names
inline constexpr const char *kObj = "Obj";
inline constexpr const char *kString = "Str";

// Built-in method names
inline constexpr const char *kMethodInit = "__init__";
inline constexpr const char *kMethodSuper = "__super__";
/// `__deinit__`: the counterpart of `__init__` (#378; docs/language/
/// 05-classes.md, "Deinitializers").  It runs once when the object is
/// destroyed, before what it holds is released: the class's own, then each
/// superclass's.  Like `__init__` it is a class's own, with no vtable slot
/// (the generated `destroy`, which has one, calls it).
inline constexpr const char *kMethodDeinit = "__deinit__";
/// `___init__`: the initializer, private to its module (docs/language/
/// 05-classes.md, "Private fields and methods").  The parser records it as
/// `__init__` with FuncDecl::isModulePrivateInit; the AST interchange form
/// and a `.pkm` interface write the method under this name again.
inline constexpr const char *kMethodInitModulePrivate = "___init__";

/// A name the `__` prefix makes private to its class or struct
/// (docs/design/visibility.md): a field or method reachable only from that
/// type's own methods.  The reserved `__init__` and `__super__` are not.
inline bool isTypePrivateName(std::string_view name) {
  return name.size() > 2 && name[0] == '_' && name[1] == '_' &&
         name != kMethodInit && name != kMethodSuper && name != kMethodDeinit;
}
/// A name the `_` prefix makes private to its module: a free function, a
/// type, or a field or method reachable anywhere in the module that declares
/// it and from no importer.
inline bool isModulePrivateName(std::string_view name) {
  return name.size() > 1 && name[0] == '_' && name[1] != '_';
}
/// A member name private either way.
inline bool isPrivateName(std::string_view name) {
  return isTypePrivateName(name) || isModulePrivateName(name);
}
/// Why @p symbol cannot be the C symbol of a `native fn`, or "" when it can:
/// it must be a C identifier (an ASCII letter or `_`, then ASCII letters,
/// digits and `_`) other than a C keyword (C11 6.4.1), so that the C
/// declaration `--emit-c` writes compiles and a linker can name it.
inline std::string_view cSymbolProblem(std::string_view symbol) {
  constexpr std::string_view kKeywords[] = {
      "auto",       "break",     "case",           "char",
      "const",      "continue",  "default",        "do",
      "double",     "else",      "enum",           "extern",
      "float",      "for",       "goto",           "if",
      "inline",     "int",       "long",           "register",
      "restrict",   "return",    "short",          "signed",
      "sizeof",     "static",    "struct",         "switch",
      "typedef",    "union",     "unsigned",       "void",
      "volatile",   "while",     "_Alignas",       "_Alignof",
      "_Atomic",    "_Bool",     "_Complex",       "_Generic",
      "_Imaginary", "_Noreturn", "_Static_assert", "_Thread_local"};
  if (symbol.empty() || (symbol[0] >= '0' && symbol[0] <= '9'))
    return "is not a C identifier";
  for (char c : symbol)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '_'))
      return "is not a C identifier";
  for (std::string_view keyword : kKeywords)
    if (symbol == keyword)
      return "is a C keyword";
  return "";
}
/// The type parameter an untyped parameter of a named function adds
/// (`fn double(x) = x * 2;` is `fn double<typeof(x)>(x: typeof(x))`): a
/// name no program can write, so it shadows no type.
inline std::string untypedParamType(std::string_view param) {
  return "typeof(" + std::string(param) + ")";
}
/// The parameter whose type @p typeParam is, when it is one an untyped
/// parameter added (see untypedParamType), else empty.
inline std::string_view untypedParamOf(std::string_view typeParam) {
  constexpr std::string_view open = "typeof(";
  if (typeParam.size() <= open.size() + 1 ||
      typeParam.substr(0, open.size()) != open || typeParam.back() != ')')
    return {};
  return typeParam.substr(open.size(), typeParam.size() - open.size() - 1);
}

inline constexpr const char *kMethodDestroy = "destroy";
inline constexpr const char *kMethodToString = "toString";
/// Str's parse into an `int`, and an `unsigned`'s value as an `int?`.
inline constexpr const char *kMethodToInt = "toInt";
inline constexpr const char *kMethodEquals = "equals";
/// An `atomic` place's operations (the concurrency prototype).
inline constexpr const char *kMethodExchange = "exchange";
inline constexpr const char *kMethodCompareExchange = "compareExchange";
/// The walk every class has after `equals` (the concurrency prototype):
/// freezes what the object holds, for `atomic`.
inline constexpr const char *kMethodWalk = "__walk";
/// The superclass link every class has after the walk: its superclass's
/// vtable, which a class arm of a `match` follows (#471).
inline constexpr const char *kMethodParent = "__parent";
/// What the compiler makes under @p name for every class: "destructor" for
/// `destroy`, "walk" for `__walk`, "superclass link" for `__parent`, or
/// nullptr for any other name.  No field, method, `static fn` or trait
/// requirement of any type is named one of these.
inline const char *compilerMemberRole(std::string_view name) {
  if (name == kMethodDestroy)
    return "destructor";
  if (name == kMethodWalk)
    return "walk";
  if (name == kMethodParent)
    return "superclass link";
  return nullptr;
}

// Traits
inline constexpr const char *kTraitShowable =
    "Showable"; ///< `view fn toString() -> Str`
/// What `Showable` was named through 0.3: an error that names it.
inline constexpr const char *kTraitShowableWas = "Show";
/// `view fn equals(other: view Self) -> bool`: the types `==` and `!=`
/// compare.  A number, bool, char, `Str` and every class (through `Obj`'s
/// `equals`); a tuple, struct, enum, optional or fixed-size array whose
/// parts are; a struct or an enum whose `impl Equatable for` block writes
/// its `equals`.  Not a function value.
inline constexpr const char *kTraitEquatable = "Equatable";
/// `view fn hash() -> int`, of a type that is Equatable too.
inline constexpr const char *kTraitHashable = "Hashable";
/// No methods: the types held in place and copied whole, which a class
/// cannot implement.
inline constexpr const char *kTraitValueType = "ValueType";
/// No methods: the types a read from a place copies (the concurrency
/// prototype, docs/design/concurrency.md "Copies and `move`"): a number,
/// bool, char, an enum of Copyable payloads, a tuple, struct, fixed array
/// or optional of Copyable parts, an `atomic` handle.  Structural, never
/// implemented.
inline constexpr const char *kTraitCopyable = "Copyable";
/// `view fn clone() -> Self`: the explicit copy of a move-only value, beside
/// the implicit `Copyable` (#369).  Every Copyable type is Cloneable, its
/// clone the copy; so are `Str`, and a struct, tuple, fixed array or
/// optional of Cloneable parts; a class opts in with `impl Cloneable for`.
inline constexpr const char *kTraitCloneable = "Cloneable";
/// No methods: the types whose ownership can move to another thread (#378;
/// docs/design/concurrency.md, "The send check"): a value, a unique object
/// or an aggregate whose parts are Sendable, a `mutex`, `atomic` or `atomic
/// shared` handle; not a `shared` or `weak` reference, a function value or
/// an `Obj`.  Structural, never implemented: what Sema::uncrossable finds
/// nothing against.
inline constexpr const char *kTraitSendable = "Sendable";
/// No methods of its own to call: the types that run code when a value of
/// them is destroyed, `__deinit__` (#378).  Every class is one, its
/// `__deinit__` doing nothing unless it declares one.  Never implemented
/// with a block.
inline constexpr const char *kTraitDeinitializable = "Deinitializable";
/// `view fn message() -> Str`: the types a `raise` takes and an error set
/// holds (docs/language/20-errors.md).  A class or a struct implements it
/// with an `impl Raisable for` block; an error-set value implements it
/// through its members.  No other type does.
inline constexpr const char *kTraitRaisable = "Raisable";
inline constexpr const char *kMethodMessage = "message";
inline constexpr const char *kMethodClone = "clone";
inline constexpr const char *kMethodHash = "hash";
/// The built-in traits a type has by its structure, which a class, a
/// struct or an enum may opt out of: `impl !Copyable for H;`, or `struct H
/// is !Copyable`.
inline bool isOptOutTrait(std::string_view n) {
  return n == kTraitSendable || n == kTraitCopyable || n == kTraitCloneable ||
         n == kTraitEquatable || n == kTraitShowable;
}
/// What a module interface records for an opt-out, where a conformance
/// names its trait: `!` and the trait, `!Copyable`.
inline bool isImplOptOut(std::string_view n) {
  return n.size() > 1 && n[0] == '!' && isOptOutTrait(n.substr(1));
}
/// What a module interface records, in the same place, for a class whose
/// objects the module's code sends to another thread (a task's argument or
/// receiver, a frozen value, a cell's): an importer's class derived from it
/// crosses too, so the importer's send check is of it
/// (Sema::checkCrossedClasses).
inline constexpr const char *kImplCrosses = "crosses";
/// The built-in traits an `impl ... for` block gives a class, a struct or
/// an enum, so the conformances a module interface records (pkm IMPL,
/// docs/design/pkm.md §3.5), and the marks above: `Showable` and
/// `Equatable` too, whose block gives a struct or an enum its own
/// `toString` or `equals`.  `ValueType` is not: it follows from a type's
/// structure, as the others do when no block gives them
/// (src/Sema/SemaTraits.cpp, traitImplOwner).
inline bool isImplBuiltinTrait(std::string_view n) {
  return n == kTraitHashable || n == kTraitCloneable || n == kTraitRaisable ||
         n == kTraitShowable || n == kTraitEquatable || n == kImplCrosses ||
         isImplOptOut(n);
}
/// Every trait the compiler declares itself, which a module's own `trait`
/// cannot take the name of and a module interface never carries as a TRAIT
/// record (docs/design/pkm.md §3.5): the ones an `impl ... for` block gives
/// above, and those a type's structure or its `Obj` root decides.
inline bool isBuiltinTrait(std::string_view n) {
  return isImplBuiltinTrait(n) || n == kTraitShowableWas ||
         n == kTraitValueType || n == kTraitCopyable || n == kTraitSendable ||
         n == kTraitDeinitializable;
}
inline constexpr const char *kSelfType = "Self"; ///< The implementing type
inline constexpr const char *kMethodLength = "len";
inline constexpr const char *kMethodConcat = "concat";

// Built-in type keyword names
inline constexpr const char *kTypeInt = "int";
inline constexpr const char *kTypeFloat = "float";
inline constexpr const char *kTypeBool = "bool";
inline constexpr const char *kTypeChar = "char";
inline constexpr const char *kTypeVoid = "void";
// The sized numeric types (docs/design/sized-types.md); `i64`, `u64` and
// `f64` are the other spellings of `int`, `unsigned` and `float`.
inline constexpr const char *kTypeI8 = "i8";
inline constexpr const char *kTypeI16 = "i16";
inline constexpr const char *kTypeI32 = "i32";
inline constexpr const char *kTypeI64 = "i64";
inline constexpr const char *kTypeU8 = "u8";
inline constexpr const char *kTypeU16 = "u16";
inline constexpr const char *kTypeU32 = "u32";
inline constexpr const char *kTypeU64 = "u64";
inline constexpr const char *kTypeUnsigned = "unsigned";
inline constexpr const char *kTypeF16 = "f16";
inline constexpr const char *kTypeF32 = "f32";
inline constexpr const char *kTypeF64 = "f64";

/// A parse method of `Str` and the type it parses into, by the type's
/// keyword (ast::builtinKindOfName resolves it).
struct StrParseMethod {
  const char *Method;
  const char *Target;
};
/// The parse methods of `Str` (docs/language/04-strings-and-conversions.md,
/// "Parsing a string"), one per primitive that parses: each gives the
/// optional of its type.  Builtins, not vtable slots.
inline constexpr StrParseMethod kStrParseMethods[] = {
    {kMethodToInt, kTypeInt},      {"toI8", kTypeI8},
    {"toI16", kTypeI16},           {"toI32", kTypeI32},
    {"toUnsigned", kTypeUnsigned}, {"toU8", kTypeU8},
    {"toU16", kTypeU16},           {"toU32", kTypeU32},
    {"toFloat", kTypeFloat},       {"toF16", kTypeF16},
    {"toF32", kTypeF32},           {"toBool", kTypeBool},
};

// Conversion constructors `Target<Source>(value)` (#64, #88): the closed set
// of specializations of the builtin types.  Sema rebinds a conversion call's
// callee to its spelled form, which is what the lowering dispatches on.
inline constexpr const char *kConvStrInt = "Str<int>";
inline constexpr const char *kConvStrFloat = "Str<float>";
inline constexpr const char *kConvStrBool = "Str<bool>";
inline constexpr const char *kConvStrChar = "Str<char>";
inline constexpr const char *kConvIntFloat = "int<float>";
inline constexpr const char *kConvFloatInt = "float<int>";
inline constexpr const char *kConvIntBool = "int<bool>";
inline constexpr const char *kConvBoolInt = "bool<int>";
inline constexpr const char *kConvIntChar = "int<char>";
inline constexpr const char *kConvCharInt = "char<int>";

// -- Runtime C symbol names

// Object
inline constexpr const char *kPaykanObjectNew = "PaykanObject_new";
inline constexpr const char *kPaykanObjectDestroy = "PaykanObject_destroy";
inline constexpr const char *kPaykanObjectToString = "PaykanObject_toString";
inline constexpr const char *kPaykanObjectEquals = "PaykanObject_equals";
inline constexpr const char *kPaykanObjectWalk = "PaykanObject_walk";
// A class's superclass link, and the class test of a `match` arm that
// follows it (#471).
inline constexpr const char *kPaykanObjectParent = "PaykanObject_parent";
inline constexpr const char *kPaykanInstanceOf = "Paykan_instance_of";
// The concurrency prototype's freeze (`atomic`): an object and
// what it holds become immortal, counted nowhere.
inline constexpr const char *kPaykanFreeze = "Paykan_freeze";
inline constexpr const char *kPaykanFreezeMem = "Paykan_freeze_mem";
// The walk a class's `__walk` makes of a reference field, and the check of
// a value moved out of borrowed storage (#368).
inline constexpr const char *kPaykanWalkChild = "Paykan_walk_child";
// Around the `__deinit__`s a class's destroy runs (#378).
inline constexpr const char *kPaykanDeinitBegin = "Paykan_deinit_begin";
inline constexpr const char *kPaykanDeinitEnd = "Paykan_deinit_end";
inline constexpr const char *kPaykanMovedUnique = "Paykan_moved_unique";
inline constexpr const char *kPaykanMovedUniqueMem = "Paykan_moved_unique_mem";
inline constexpr const char *kPaykanPanicMoved = "Paykan_panic_moved";
inline constexpr const char *kPaykanObjectVtable = "PaykanObject_vtable";

// String
inline constexpr const char *kPaykanStringFromChar = "PaykanString_from_char";
inline constexpr const char *kPaykanStringCharAt = "PaykanString_char_at";
inline constexpr const char *kPaykanStringNew = "PaykanString_new";
inline constexpr const char *kPaykanStringOwned = "PaykanString_owned";
inline constexpr const char *kPaykanStringDestroy = "PaykanString_destroy";
inline constexpr const char *kPaykanStringFromInt = "PaykanString_from_int";
inline constexpr const char *kPaykanStringFromUint = "PaykanString_from_uint";
inline constexpr const char *kPaykanStringParseUint = "PaykanString_parse_uint";
inline constexpr const char *kPaykanStringParseInt = "PaykanString_parse_int";
inline constexpr const char *kPaykanStringParseFloat =
    "PaykanString_parse_float";
inline constexpr const char *kPaykanStringParseBool = "PaykanString_parse_bool";
inline constexpr const char *kPaykanStringParseF32 = "PaykanString_parse_f32";
inline constexpr const char *kPaykanStringParseF16 = "PaykanString_parse_f16";
inline constexpr const char *kPaykanStringFromFloat = "PaykanString_from_float";
inline constexpr const char *kPaykanStringFromBool = "PaykanString_from_bool";
inline constexpr const char *kPaykanStringToString = "PaykanString_toString";
inline constexpr const char *kPaykanStringEquals = "PaykanString_equals";
inline constexpr const char *kPaykanStringLength = "PaykanString_length";
inline constexpr const char *kPaykanStringConcat = "PaykanString_concat";
inline constexpr const char *kPaykanStringAt = "PaykanString_at";
inline constexpr const char *kPaykanStringVtable = "PaykanString_vtable";

// Tuples and structs, through their layouts
inline constexpr const char *kPaykanTupleToString = "PaykanTuple_toString";
inline constexpr const char *kPaykanTupleEquals = "PaykanTuple_equals";
inline constexpr const char *kPaykanStructToString = "PaykanStruct_toString";
inline constexpr const char *kPaykanStructEquals = "PaykanStruct_equals";
inline constexpr const char *kPaykanEnumToString = "PaykanEnum_toString";
inline constexpr const char *kPaykanEnumEquals = "PaykanEnum_equals";

// Type descriptors: for the C code of generic native functions
inline constexpr const char *kPaykanTypeCopy = "PaykanType_copy";
inline constexpr const char *kPaykanTypeDrop = "PaykanType_drop";
inline constexpr const char *kPaykanTypeIsUnset = "PaykanType_isUnset";

// Buffer: called only by the standard library's native functions
inline constexpr const char *kPaykanBufferNew = "PaykanBuffer_new";
inline constexpr const char *kPaykanBufferLen = "PaykanBuffer_len";
inline constexpr const char *kPaykanBufferGet = "PaykanBuffer_get";
inline constexpr const char *kPaykanBufferCopy = "PaykanBuffer_copy";
inline constexpr const char *kPaykanBufferSet = "PaykanBuffer_set";
inline constexpr const char *kPaykanBufferReserve = "PaykanBuffer_reserve";
inline constexpr const char *kPaykanBufferGrow = "PaykanBuffer_grow";
inline constexpr const char *kPaykanBufferShrink = "PaykanBuffer_shrink";
inline constexpr const char *kPaykanBufferIsSet = "PaykanBuffer_isSet";
inline constexpr const char *kPaykanBufferPop = "PaykanBuffer_pop";
inline constexpr const char *kPaykanBufferSwap = "PaykanBuffer_swap";
/// `mem::swap<T>(a: inout T, b: inout T)`: each place takes the other's
/// value, with the references it owns (#369).
inline constexpr const char *kPaykanMemSwap = "Paykan_mem_swap";
inline constexpr const char *kPaykanMemMoveOut = "Paykan_mem_move_out";
inline constexpr const char *kPaykanBufferTryGrow = "PaykanBuffer_tryGrow";
inline constexpr const char *kPaykanBufferTryReserve =
    "PaykanBuffer_tryReserve";
/// PaykanBuffer_len's body, a static inline function of Runtime.h (not an
/// ABI symbol): what the C of --emit-c calls instead.  The LLVM path reads
/// the buffer's `len` itself (src/Backends/MLIR/ToLLVM/ToLLVM.cpp).
inline constexpr const char *kPaykanBufferLenInline = "PaykanBuffer_len_inline";
/// What each Buffer function may do to the values a buffer holds: let go of
/// some of them, of its type argument's type (the one it overwrites, the
/// ones it shrinks away, the one it moves out to its caller), or none.  None of
/// them replaces the buffer an `inout Obj` handle names, keeps a value, or runs
/// program code.  The lowering reads a call of one by it
/// (src/Lowering/LoweringHolds.cpp, nativeEffect), and
/// tests/Runtime/BufferTests.cpp checks it against src/Runtime/Buffer.c.
struct BufferFunction {
  const char *Symbol;
  bool Drops;
};
inline constexpr BufferFunction kPaykanBufferFunctions[] = {
    {kPaykanBufferNew, false},        {kPaykanBufferLen, false},
    {kPaykanBufferGet, false},        {kPaykanBufferCopy, false},
    {kPaykanBufferSet, true},         {kPaykanBufferReserve, false},
    {kPaykanBufferGrow, false},       {kPaykanBufferShrink, true},
    {kPaykanBufferIsSet, false},      {kPaykanBufferTryGrow, false},
    {kPaykanBufferTryReserve, false}, {kPaykanBufferPop, true},
    {kPaykanBufferSwap, false},
};

// The concurrency prototype's `atomic int` cell (src/Runtime/Atomic.c).
inline constexpr const char *kPaykanAtomicArrayNew = "PaykanAtomicArray_new";
inline constexpr const char *kPaykanAtomicArrayClone =
    "PaykanAtomicArray_clone";
inline constexpr const char *kPaykanAtomicArrayLoad = "PaykanAtomicArray_load";
inline constexpr const char *kPaykanAtomicArrayStore =
    "PaykanAtomicArray_store";
inline constexpr const char *kPaykanAtomicArrayAdd = "PaykanAtomicArray_add";
inline constexpr const char *kPaykanAtomicArrayExchange =
    "PaykanAtomicArray_exchange";
inline constexpr const char *kPaykanAtomicArrayCompareExchange =
    "PaykanAtomicArray_compare_exchange";
inline constexpr const char *kPaykanAtomicArrayFLoad =
    "PaykanAtomicArray_fload";
inline constexpr const char *kPaykanAtomicArrayFStore =
    "PaykanAtomicArray_fstore";
inline constexpr const char *kPaykanAtomicArrayFAdd = "PaykanAtomicArray_fadd";
inline constexpr const char *kPaykanAtomicArrayFExchange =
    "PaykanAtomicArray_fexchange";
inline constexpr const char *kPaykanAtomicArrayFCompareExchange =
    "PaykanAtomicArray_fcompare_exchange";
inline constexpr const char *kPaykanAtomicNew = "PaykanAtomic_new";
inline constexpr const char *kPaykanAtomicLoad = "PaykanAtomic_load";
inline constexpr const char *kPaykanAtomicStore = "PaykanAtomic_store";
inline constexpr const char *kPaykanAtomicAdd = "PaykanAtomic_add";
inline constexpr const char *kPaykanAtomicExchange = "PaykanAtomic_exchange";
inline constexpr const char *kPaykanAtomicCompareExchange =
    "PaykanAtomic_compare_exchange";
// The same cell holding a float's bits.
inline constexpr const char *kPaykanAtomicFNew = "PaykanAtomic_fnew";
inline constexpr const char *kPaykanAtomicFLoad = "PaykanAtomic_fload";
inline constexpr const char *kPaykanAtomicFStore = "PaykanAtomic_fstore";
inline constexpr const char *kPaykanAtomicFAdd = "PaykanAtomic_fadd";
inline constexpr const char *kPaykanAtomicFExchange = "PaykanAtomic_fexchange";
inline constexpr const char *kPaykanAtomicFCompareExchange =
    "PaykanAtomic_fcompare_exchange";
// The prototype's `mutex` cell (src/Runtime/Mutex.c).
inline constexpr const char *kPaykanMutexNew = "PaykanMutex_new";
inline constexpr const char *kPaykanMutexLock = "PaykanMutex_lock";
inline constexpr const char *kPaykanMutexUnlock = "PaykanMutex_unlock";

// The standard library's ::io (stdlib/io.pkn): reached only through its
// `native fn`s
inline constexpr const char *kPaykanIoOpen = "Paykan_io_open";
inline constexpr const char *kPaykanIoClose = "Paykan_io_close";
inline constexpr const char *kPaykanIoWrite = "Paykan_io_write";
inline constexpr const char *kPaykanIoReadln = "Paykan_io_readln";
inline constexpr const char *kPaykanIoReadBytes = "Paykan_io_readbytes";
inline constexpr const char *kPaykanIoRead = "Paykan_io_read";
inline constexpr const char *kPaykanIoStdin = "Paykan_io_stdin";
// ... and ::error's (stdlib/error.pkn)
inline constexpr const char *kPaykanErrorCode = "Paykan_error_code";
inline constexpr const char *kPaykanErrorText = "Paykan_error_text";
// ... and ::collections's string functions (stdlib/collections.pkn)
inline constexpr const char *kPaykanStringSlice = "PaykanString_slice";
inline constexpr const char *kPaykanStringFind = "PaykanString_find";

// Reached only through a `native fn` of the standard library
inline constexpr const char *kPaykanPanicMessage = "Paykan_panic_message";
inline constexpr const char *kPaykanPanicValue = "Paykan_panic_value";
inline constexpr const char *kPaykanUnreachableView = "Paykan_unreachable_view";

// Hash: `hash()` of the builtin Hashable types
inline constexpr const char *kPaykanIntHash = "PaykanInt_hash";
inline constexpr const char *kPaykanStringHash = "PaykanString_hash";

// Printing: reached only through the natives of the standard library's ::io
inline constexpr const char *kPaykanPrint = "Paykan_print";
inline constexpr const char *kPaykanPrintln = "Paykan_println";
inline constexpr const char *kPaykanErrPrint = "Paykan_printerr";
inline constexpr const char *kPaykanErrPrintln = "Paykan_printerrln";
// Program arguments (the entry point's, for `main(args: view [Str])`)
inline constexpr const char *kPaykanArgsNew = "Paykan_args_new";
inline constexpr const char *kPaykanArgsFree = "Paykan_args_free";

// Runtime panics (noreturn)
inline constexpr const char *kPaykanPanicDivByZero = "Paykan_panic_div_by_zero";
inline constexpr const char *kPaykanPanicDivOverflow =
    "Paykan_panic_div_overflow";
inline constexpr const char *kPaykanPanicFloatToInt =
    "Paykan_panic_float_to_int";
inline constexpr const char *kPaykanPanicIntToChar = "Paykan_panic_int_to_char";
/// The panic of `char<S>` for a source other than `int`, which it names
inline constexpr const char *kPaykanPanicToChar = "Paykan_panic_to_char";
inline constexpr const char *kPaykanPanicFloatToType =
    "Paykan_panic_float_to_type";
inline constexpr const char *kPaykanPanicForStep = "Paykan_panic_for_step";
inline constexpr const char *kPaykanPanicPureVirtual =
    "Paykan_panic_pure_virtual";
/// `f16` rounding (docs/design/sized-types.md)
inline constexpr const char *kPaykanRoundF16 = "Paykan_round_f16";
/// `f32<int>` and `f32<unsigned>`, rounded once
inline constexpr const char *kPaykanIntToF32 = "Paykan_int_to_f32";
inline constexpr const char *kPaykanUintToF32 = "Paykan_uint_to_f32";
inline constexpr const char *kPaykanPanicIndex = "Paykan_panic_index";
/// A buffer's element read in place (the concurrency prototype) at an
/// index outside 0..len-1: the runtime's own message, the index unsigned.
inline constexpr const char *kPaykanPanicBufferIndex =
    "Paykan_panic_buffer_index";
inline constexpr const char *kPaykanPanicBufferUnset =
    "Paykan_panic_buffer_unset";

// Reference counting
inline constexpr const char *kPaykanSharedNew = "PaykanShared_new";
inline constexpr const char *kPaykanSharedGet = "PaykanShared_get";
inline constexpr const char *kPaykanDispose = "Paykan_dispose";
inline constexpr const char *kPaykanWeakNew = "Paykan_weak_new";
inline constexpr const char *kPaykanWeakLoad = "Paykan_weak_load";
inline constexpr const char *kPaykanWeakRelease = "Paykan_weak_release";
inline constexpr const char *kPaykanRetain = "Paykan_retain";
inline constexpr const char *kPaykanRelease = "Paykan_release";
/// The count a buffer read in place holds across an index that runs code
/// (Runtime.h): atomic, as the iterations of a `parallel for` take it.
inline constexpr const char *kPaykanRetainRead = "Paykan_retain_read";
inline constexpr const char *kPaykanReleaseRead = "Paykan_release_read";
// Their fast paths, Runtime.h's static inline functions (not ABI symbols):
// what the C of --emit-c calls instead, and for a box that is never null
// (a `retain nonnull`'s, docs/pir.md §6) the ones that make no test for it.
inline constexpr const char *kPaykanRetainInline = "Paykan_retain_inline";
inline constexpr const char *kPaykanReleaseInline = "Paykan_release_inline";
inline constexpr const char *kPaykanRetainNonNullInline =
    "Paykan_retain_nonnull_inline";
inline constexpr const char *kPaykanReleaseNonNullInline =
    "Paykan_release_nonnull_inline";
/// PaykanString_owned's test of its argument, in place (#363): Runtime.h's
/// static inline function for the C path; the LLVM path emits the same.
inline constexpr const char *kPaykanStringOwnedInline =
    "PaykanString_owned_inline";

// Tracking heap allocator.  Generated code allocates object structs through
// kPaykanMalloc too, so its allocations are counted with the runtime's own
// (src/Runtime/Heap.c).
inline constexpr const char *kPaykanMalloc = "Paykan_malloc";
inline constexpr const char *kPaykanRealloc = "Paykan_realloc";
inline constexpr const char *kPaykanFree = "Paykan_free";
inline constexpr const char *kPaykanHeapReset = "Paykan_heap_reset";
// What an executable's entry code calls under PAYKAN_TRACK_HEAP, with
// kPaykanHeapReset.
inline constexpr const char *kPaykanHeapSetTracking =
    "Paykan_heap_set_tracking";
inline constexpr const char *kPaykanHeapDump = "Paykan_heap_dump";
inline constexpr const char *kPaykanHeapLiveBlocks = "Paykan_heap_live_blocks";
// What an executable's entry code calls before the program's `main`: the
// handler that says a call went too deep (src/Runtime/Stack.c).
inline constexpr const char *kPaykanStackGuard = "Paykan_stack_guard_install";
inline constexpr const char *kPaykanHeapLiveBytes = "Paykan_heap_live_bytes";

// -- Environment variables

inline constexpr const char *kPaykanStdlibEnv = "PAYKAN_STDLIB";
/// Set (to any value): a program tracks its heap and prints the statistics
/// at exit, as under `paykan run --track-heap` (an executable's entry code
/// reads it too).
inline constexpr const char *kPaykanTrackHeapEnv = "PAYKAN_TRACK_HEAP";
/// `:`-separated directories of prebuilt `.pkm` modules, searched after the
/// --module-path directories.
inline constexpr const char *kPaykanModulePathEnv = "PAYKAN_MODULE_PATH";
/// Set by the plugin host for a program it runs with no arguments, which it
/// starts with one empty argv[0]: the runtime's Paykan_args_new then gives
/// an empty slice, and unsets it (src/Runtime/IO.c spells it too).  Private:
/// not for users to set.
inline constexpr const char *kPaykanHostNoArgsEnv = "__PAYKAN_HOST_NO_ARGS";

// -- Module system

inline constexpr const char *kQualSep = "::"; ///< Module qualifier separator
/// The canonical name of the standard library's module of buffers and boxes
/// (`import ::memory as mem;`), whose `Buffer<T>` holds the runtime's buffer
/// object.
inline constexpr const char *kModuleMemory = "::memory";
/// Prefix of the qualifier an importer registers a module under for the
/// bodies of its templates (Sema::hiddenQualifier); no source can spell it.
inline constexpr const char *kHiddenQualPrefix = "$";
/// Prefix of an archetype's name (`%T`), the move-only class Sema's
/// archetype check gives a template's type parameter `T` (#368); no source
/// can spell it, and no module's interface holds it.
inline constexpr const char *kArchetypePrefix = "%";
inline constexpr const char *kStdlibDir =
    "stdlib"; ///< Standard library subdirectory

// -- Paykan language keywords

/// The grammar's keywords (docs/grammar.md section 1), which every frontend
/// lexes as keywords (paykan/Keywords.h).
inline constexpr const char *kKwImport = "import";
inline constexpr const char *kKwAs = "as";
inline constexpr const char *kKwClass = "class";
inline constexpr const char *kKwStruct = "struct";
inline constexpr const char *kKwEnum = "enum";
inline constexpr const char *kKwMatch = "match";
inline constexpr const char *kKwFn = "fn";
inline constexpr const char *kKwNative = "native";
inline constexpr const char *kKwReturn = "return";
inline constexpr const char *kKwIf = "if";
inline constexpr const char *kKwThen = "then";
inline constexpr const char *kKwElse = "else";
inline constexpr const char *kKwElif = "elif"; ///< an if-statement's `else if`
inline constexpr const char *kKwWhile = "while";
inline constexpr const char *kKwFor = "for";
inline constexpr const char *kKwBreak = "break";
inline constexpr const char *kKwContinue = "continue";
inline constexpr const char *kKwTrue = "True";
inline constexpr const char *kKwFalse = "False";
inline constexpr const char *kKwNone = "None";
/// `_` alone; a longer identifier that starts with `_` is an identifier.
inline constexpr const char *kKwUnderscore = "_";
inline constexpr const char *kKwView = "view";
inline constexpr const char *kKwInout = "inout";
inline constexpr const char *kKwLet = "let";
inline constexpr const char *kKwWeak = "weak";
inline constexpr const char *kKwStatic = "static";
inline constexpr const char *kKwTrait = "trait";
inline constexpr const char *kKwFinal = "final";
// Logical operators (docs/grammar.md section 3).
inline constexpr const char *kKwAnd = "and";
inline constexpr const char *kKwOr = "or";
inline constexpr const char *kKwNot = "not";
// Concurrency (docs/language/19-concurrency.md).
inline constexpr const char *kKwMove = "move";
inline constexpr const char *kKwAsync = "async";
inline constexpr const char *kKwAwait = "await";
inline constexpr const char *kKwParallel = "parallel";
inline constexpr const char *kKwAtomic = "atomic";
inline constexpr const char *kKwShared = "shared";
inline constexpr const char *kKwMutex = "mutex";
inline constexpr const char *kKwLock = "lock";
inline constexpr const char *kKwMutable = "mutable";
inline constexpr const char *kKwFuture = "future";
// Error results (docs/language/20-errors.md).
inline constexpr const char *kKwRaise = "raise";
inline constexpr const char *kKwTry = "try";

inline constexpr const char *kSelf = "self"; ///< Receiver parameter in methods

// -- IR / ABI naming conventions

/// Separator between class and method in the PIR names of methods and
/// destructors (`K.w`, `K.destroy`, `K.__init__`).  '.' cannot occur in a
/// Paykan identifier, so these never clash with a user function (`fn K_w`).
inline constexpr const char *kNameSep = ".";
/// What an `async fn` named `f` runs as a task: `f` itself is the plain
/// function that starts it (ModuleLowering::emitAsyncStart).
inline constexpr const char *kAsyncTaskSuffix = "$task";

/// The struct of the fields of variant @p variant of the enum @p enumName,
/// a name no declaration can take: `E::V`.  An enum a module declares is
/// named by its module (`$lib::E`, Sema::canonicalTypeName), and
/// `$lib::E::V` is the name of type `V` of module `lib::E`, so the struct
/// of such an enum's variant is `$lib::E.V`.
inline std::string variantStructName(std::string_view enumName,
                                     std::string_view variant) {
  std::string name(enumName);
  name += enumName.starts_with(kHiddenQualPrefix) ? kNameSep : kQualSep;
  name += variant;
  return name;
}

/// @p text, a message that names what a module file holds, with the hidden
/// qualifier taken off each name under one (`class '$geo::Circle'` reads
/// `class 'geo::Circle'`), as Sema::plainDisplayName shows a name: a `$`
/// that starts a qualified name, not one inside a name (`f$task`).
inline std::string withoutHiddenPrefixes(std::string_view text) {
  auto nameChar = [](char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_';
  };
  const std::string_view prefix(kHiddenQualPrefix);
  std::string shown;
  shown.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    if ((i == 0 || !nameChar(text[i - 1])) &&
        text.substr(i).starts_with(prefix)) {
      size_t end = i + prefix.size();
      while (end < text.size() && (nameChar(text[end]) || text[end] == ':'))
        ++end;
      if (text.substr(i + prefix.size(), end - i - prefix.size())
              .find(kQualSep) != std::string_view::npos) {
        i += prefix.size() - 1;
        continue;
      }
    }
    shown += text[i];
  }
  return shown;
}

/// The type a PIR function of a type is named after: @p name up to its
/// first '.' or "::" outside `<...>` and `(...)` (`Box<int>.get`,
/// `Box<int>::make` -> `Box<int>`), or all of it (a constructor, a free
/// function).  A function type's `->` closes nothing.  A module's type is
/// named under its module's hidden qualifier (`$lib::Box<int>.get` ->
/// `$lib::Box<int>`), whose "::"s end nothing before the type's arguments.
inline std::string_view ownerTypeName(std::string_view name) {
  int depth = 0;
  bool qualified = name.starts_with(kHiddenQualPrefix);
  for (size_t i = 0; i < name.size(); ++i) {
    const char c = name[i];
    if (c == '<' || c == '(')
      ++depth;
    else if (c == '-' && i + 1 < name.size() && name[i + 1] == '>')
      ++i;
    else if (c == '>' || c == ')')
      qualified = --depth != 0 && qualified;
    else if (depth == 0 &&
             (c == '.' || (!qualified && c == ':' && i + 1 < name.size() &&
                           name[i + 1] == ':')))
      return name.substr(0, i);
  }
  return name;
}
/// The type arguments of the instance named @p name (`Box<int, (int) ->
/// Str>`), as instantiationName spells them, ", "-separated; none when
/// @p name names no instance (it has no '<' or does not end with '>').  A
/// function type's `->` closes nothing.
inline std::vector<std::string_view> instanceArgs(std::string_view name) {
  std::vector<std::string_view> args;
  const size_t open = name.find('<');
  if (open == std::string_view::npos || !name.ends_with('>'))
    return args;
  int depth = 0;
  size_t start = open + 1;
  for (size_t i = start; i + 1 < name.size(); ++i) {
    const char c = name[i];
    if (c == '<' || c == '(')
      ++depth;
    else if (c == '-' && name[i + 1] == '>')
      ++i;
    else if (c == '>' || c == ')')
      --depth;
    else if (c == ',' && depth == 0) {
      args.push_back(name.substr(start, i - start));
      start = i + 2;
    }
  }
  args.push_back(name.substr(start, name.size() - 1 - start));
  return args;
}
inline constexpr const char *kExternDupSep =
    "."; ///< Suffix separator making a module extern's PIR name unique
inline constexpr const char *kVTableSuffix =
    "_vtable"; ///< Suffix for vtable global symbols
inline constexpr const char *kStructSuffix =
    "_struct"; ///< Suffix for LLVM struct type names

// -- Cache

inline constexpr const char *kCacheDir = ".paykan_cache";

// -- JIT sync list
//
// Every runtime symbol the lowering may reference: a function or global it
// declares as a `$rt.` extern, including a builtin method resolved into a
// user class's vtable slot.  JIT.cpp asserts in debug builds that every name
// here is in kRuntimeSymbols, catching Names.h / JIT.cpp drift at startup.
inline constexpr const char *kCodeGenRequiredSymbols[] = {
    // Memory / RC
    kPaykanMalloc,
    kPaykanFree,
    kPaykanRetain,
    kPaykanRelease,
    kPaykanRetainRead,
    kPaykanReleaseRead,
    kPaykanSharedNew,
    kPaykanSharedGet,
    kPaykanDispose,
    kPaykanWeakNew,
    kPaykanWeakLoad,
    kPaykanWeakRelease,
    kPaykanAtomicArrayNew,
    kPaykanAtomicArrayClone,
    kPaykanAtomicArrayLoad,
    kPaykanAtomicArrayStore,
    kPaykanAtomicArrayAdd,
    kPaykanAtomicArrayExchange,
    kPaykanAtomicArrayCompareExchange,
    kPaykanAtomicArrayFLoad,
    kPaykanAtomicArrayFStore,
    kPaykanAtomicArrayFAdd,
    kPaykanAtomicArrayFExchange,
    kPaykanAtomicArrayFCompareExchange,
    kPaykanAtomicNew,
    kPaykanAtomicLoad,
    kPaykanAtomicStore,
    kPaykanAtomicAdd,
    kPaykanAtomicExchange,
    kPaykanAtomicCompareExchange,
    kPaykanAtomicFNew,
    kPaykanAtomicFLoad,
    kPaykanAtomicFStore,
    kPaykanAtomicFAdd,
    kPaykanAtomicFExchange,
    kPaykanAtomicFCompareExchange,
    kPaykanMutexNew,
    kPaykanMutexLock,
    kPaykanMutexUnlock,
    kPaykanObjectWalk,
    kPaykanObjectParent,
    kPaykanInstanceOf,
    kPaykanFreeze,
    kPaykanFreezeMem,
    kPaykanWalkChild,
    kPaykanDeinitBegin,
    kPaykanDeinitEnd,
    kPaykanMovedUnique,
    kPaykanMovedUniqueMem,
    kPaykanPanicMoved,
    // Panics
    kPaykanPanicDivByZero,
    kPaykanPanicDivOverflow,
    kPaykanPanicFloatToInt,
    kPaykanPanicFloatToType,
    kPaykanPanicIntToChar,
    kPaykanPanicToChar,
    kPaykanPanicIndex,
    kPaykanPanicBufferIndex,
    kPaykanPanicBufferUnset,
    kPaykanPanicForStep,
    kPaykanPanicPureVirtual,
    // String
    kPaykanStringNew,
    kPaykanStringOwned,
    kPaykanStringDestroy,
    kPaykanStringConcat,
    kPaykanStringCharAt,
    kPaykanStringFromInt,
    kPaykanStringFromUint,
    kPaykanStringFromFloat,
    kPaykanStringFromBool,
    kPaykanStringFromChar,
    kPaykanStringParseInt,
    kPaykanStringParseUint,
    kPaykanStringParseFloat,
    kPaykanStringParseBool,
    kPaykanStringParseF32,
    kPaykanStringParseF16,
    // Sized numeric types
    kPaykanRoundF16,
    kPaykanIntToF32,
    kPaykanUintToF32,
    // Hash
    kPaykanIntHash,
    kPaykanStringHash,
    // Tuples and structs
    kPaykanTupleToString,
    kPaykanTupleEquals,
    kPaykanStructToString,
    kPaykanStructEquals,
    kPaykanEnumToString,
    kPaykanEnumEquals,
    // Builtin methods inherited into user-class vtable slots
    kPaykanObjectDestroy,
    kPaykanObjectToString,
    kPaykanObjectEquals,
    kPaykanStringToString,
    kPaykanStringEquals,
    kPaykanStringLength,
};

/// The runtime functions that never return: every one Runtime.h declares
/// PAYKAN_NORETURN.  The LLVM path declares them `noreturn` too, so a panic
/// guard's branch ends at its call (the C path has Runtime.h's prototypes).
inline constexpr const char *kNoReturnRuntimeFunctions[] = {
    kPaykanPanicDivByZero,   kPaykanPanicDivOverflow, kPaykanPanicFloatToInt,
    kPaykanPanicFloatToType, kPaykanPanicIntToChar,   kPaykanPanicToChar,
    kPaykanPanicIndex,       kPaykanPanicBufferIndex, kPaykanPanicForStep,
    kPaykanPanicPureVirtual, kPaykanPanicMessage,     kPaykanPanicValue,
    kPaykanUnreachableView,  kPaykanPanicBufferUnset,
};
/// The runtime functions that write no memory a program can reach: they
/// read memory, and the panic of a bad index or an unset slot writes only
/// the C library's (its streams, errno) before it aborts.  The LLVM path
/// declares them so (`memory(read, inaccessiblemem: readwrite, errnomem:
/// readwrite)`) and `nounwind`, so that a loop that only reads a buffer
/// reads its length once: a walk of a List<int> comparing each element.
inline constexpr const char *kReadOnlyRuntimeFunctions[] = {
    kPaykanBufferGet,
};
/// @p symbol is one of kNoReturnRuntimeFunctions.
inline bool isNoReturnRuntimeFunction(std::string_view symbol) {
  for (std::string_view name : kNoReturnRuntimeFunctions)
    if (name == symbol)
      return true;
  return false;
}

// -- Kinds of values
//
// The `kind` word of a PaykanType (src/Runtime/Runtime.h, "Generic native
// functions"), which the lowering emits for each type argument, and of each
// element of a tuple's layout ("Tuples").  Must match PaykanTypeKind (a
// static_assert in the codegen tests checks it).

enum NativeTypeKind : unsigned char {
  kNativeKindInt = 0,      // int64_t (also enum values)
  kNativeKindFloat = 1,    // double
  kNativeKindBool = 2,     // bool
  kNativeKindChar = 3,     // int8_t
  kNativeKindObject = 4,   // PaykanShared*, never null
  kNativeKindOptional = 5, // PaykanShared*, null for None, or inline
  kNativeKindTuple = 6,    // its elements in place
  kNativeKindStruct = 7,   // a struct's fields in place, with their names
                           // (only in a layout, never a PaykanType's kind)
  kNativeKindUInt = 8,     // uint64_t (`unsigned`); the narrower sized
                           // integers and floats are kInt and kFloat
  kNativeKindEnum = 9,     // an enum's tag, and a tagged union's fields
                           // (only in a layout, never a PaykanType's kind)
  kNativeKindCustom = 10,  // a struct or an enum that writes its own
                           // `equals` or `toString` (only in a layout)
  kNativeKindArray = 11,   // a fixed-size array's elements (only in a
                           // layout)
};

// -- Names of lowering-generated globals and values

inline constexpr const char *kStrGlobalName = ".str";
inline constexpr const char *kInt2FPName = "int2fp";
inline constexpr const char *kTupleLayoutGlobalName = ".tuple";
inline constexpr const char *kStructLayoutGlobalName = ".struct";
inline constexpr const char *kEnumLayoutGlobalName = ".enum";

// -- Function values (docs/language/14-function-types.md)
//
// A function value is its code and its closure, held in place.  The code of
// a lambda is the function `fn.<module>.N.call`, and its closure, when it
// captures anything, an object of the class `fn.<module>.N` with an object's
// vtable; a named function used as a value is the code
// `fn.ref.<module>.<function>.call`, which forwards to it.  The names are
// ones no identifier can spell, unique across the program's modules, and
// mangled by the backends like `Box<int>`.
inline constexpr const char *kClosureClassPrefix = "fn.";
inline constexpr const char *kClosureRefPrefix = "fn.ref.";
inline constexpr const char *kClosureCall = "call";

// -- A layout's own functions (Runtime.h, "Tuples")
//
// A struct or an enum that writes its own `equals` or `toString` is a CUSTOM
// entry of the layouts it is a part of; the runtime calls it through the
// function `slot.<module>.N.eq`, `(ptr a, ptr b) -> i64`, or
// `slot.<module>.N.str`, `(ptr value) -> box`, which call the method on the
// value in place.
inline constexpr const char *kSlotFnPrefix = "slot.";
inline constexpr const char *kSlotFnEquals = "eq";
inline constexpr const char *kSlotFnText = "str";

} // namespace names
} // namespace paykan
