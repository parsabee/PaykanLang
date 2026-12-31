// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// Paykan language runtime — the C ABI of the builtin class types, shared by
// the runtime, the generated code (the C of --emit-c includes this header,
// the LLVM IR follows it) and the JIT's symbol table.
//
// Every Paykan object begins with a pointer to its class's vtable: an array
// of PaykanMethod slots (see "Object" below) whose layout mirrors the
// ClassType::VTable vector built during AST bootstrapping:
//
//   Object vtable  : [0] destroy  [1] toString  [2] equals
//   String vtable  : Object's, then [3] length  [4] concat

#ifndef PAYKAN_RUNTIME_H
#define PAYKAN_RUNTIME_H

#include <float.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// Portable noreturn attribute: `_Noreturn` is C11-only and not valid C++,
// but this header is included from both the C runtime and the C++ compiler.
#ifdef __cplusplus
#define PAYKAN_NORETURN [[noreturn]]
#else
#define PAYKAN_NORETURN _Noreturn
#endif

// An allocator: what it returns is a fresh block that no other pointer
// reaches, of the size its first argument gives (the LLVM backend gives
// Paykan_malloc's declaration the same attributes, ToLLVM.cpp).
#if defined(__GNUC__) || defined(__clang__)
#define PAYKAN_MALLOC __attribute__((malloc, alloc_size(1)))
#else
#define PAYKAN_MALLOC
#endif

// -- Runtime ABI version
//
// The ABI of the generated code (object layout, vtable slots, calling
// conventions, symbol naming), versioned like every format by the release:
// major * 10000 + minor * 100 + patch.  Code compiled against another
// runtime is never linked or loaded: the backend's bitcode cache and every
// .pkm module file record it (docs/design/pkm.md §2.2, tag 0x09).  It is
// spelled out here, for C, and the compiler checks it is its own release's
// (kVersionNumber, a static_assert in src/Modules/ModuleResolver.cpp).
#define PAYKAN_RUNTIME_ABI_VERSION 300 /* 0.3.0 */

// -- The ownership mask
//
// A function of the generated code that takes a reference (a box parameter,
// PaykanShared *) takes one more argument after its own: `uint64_t owned`,
// the ownership mask.  Bit k is about the k-th box parameter, counting box
// parameters only: set, the caller hands its reference over (the callee
// releases it, keeps it or hands it on); clear, the caller lends it, keeping
// the object alive until the call returns (the callee releases nothing and
// retains what it keeps).  The 65th box parameter and those after it have no
// bit: they are always handed over.  A vtable slot or a function value that
// takes a box takes the mask too (PAYKAN_SLOT_EQUALS); the runtime's own
// functions and a native function's C function take none, and borrow what
// they are given (docs/pir.md §3, §8).

// -- Target assumptions
//
// The runtime and the generated code, C (which includes this header) and
// LLVM IR, all rely on these implementation-defined properties.
// docs/c-backend.md ("Target assumptions") explains where each one is used.
// They hold on every supported target (LP64 Linux and macOS); a target that
// breaks one fails to compile here instead of miscompiling.

#ifdef __cplusplus
#define PAYKAN_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define PAYKAN_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

#ifndef INTPTR_MAX
#error "Paykan needs intptr_t (pointers are stored in 8-byte integer slots)"
#endif

PAYKAN_STATIC_ASSERT(CHAR_BIT == 8, "Paykan needs 8-bit bytes");
PAYKAN_STATIC_ASSERT(sizeof(void *) == 8 && sizeof(intptr_t) == 8,
                     "Paykan needs 8-byte pointers (an LP64 target)");
PAYKAN_STATIC_ASSERT(sizeof(unsigned long) == 8,
                     "Paykan needs an 8-byte unsigned long (an LP64 target)");
PAYKAN_STATIC_ASSERT(sizeof(void (*)(void)) == sizeof(void *),
                     "Paykan needs function pointers the size of a pointer");
PAYKAN_STATIC_ASSERT(sizeof(double) == 8 && sizeof(int64_t) == sizeof(double),
                     "Paykan needs an 8-byte double");
// IEEE 754 binary64 doubles.  __STDC_IEC_559__ (full Annex F conformance) is
// not required: glibc's compilers define it, Apple's clang does not, and the
// generated code only relies on the binary64 format, its NaN and infinity.
PAYKAN_STATIC_ASSERT(FLT_RADIX == 2 && DBL_MANT_DIG == 53 &&
                         DBL_MAX_EXP == 1024 && DBL_MIN_EXP == -1021,
                     "Paykan needs IEEE 754 binary64 doubles");
// IEEE 754 binary32 floats: an f32 value is a double rounded through a C
// float (the C path's `(float)` casts, Paykan_int_to_f32, `s.toF32()`).
PAYKAN_STATIC_ASSERT(FLT_MANT_DIG == 24 && FLT_MAX_EXP == 128 &&
                         FLT_MIN_EXP == -125,
                     "Paykan needs IEEE 754 binary32 floats");
// Two's complement, and an out-of-range conversion to a signed type wraps
// modulo 2^N (C11 6.3.1.3p3 leaves it implementation-defined): integer
// arithmetic is done in uint64_t and converted back to int64_t.
PAYKAN_STATIC_ASSERT(~0 == -1 && (int64_t)UINT64_MAX == -1 &&
                         (int64_t)(UINT64_C(1) << 63) == INT64_MIN,
                     "Paykan needs two's complement, wrapping conversions");

// -- Forward declarations

typedef struct PaykanObject PaykanObject;
typedef struct PaykanString PaykanString;
/// A strong reference to an object: the object's own pointer (the reference
/// counts live in the object's header, so an object is one allocation).
/// The name marks a pointer that holds a reference, counted in `strong`:
/// a PaykanShared* is owned (+1) or borrowed, a PaykanObject* is a raw
/// alias.  See "Shared" below.
typedef struct PaykanObject PaykanShared;
/// A weak reference to an object: its pointer again, counted in `weak`.
/// Loading one (Paykan_weak_load) gives a strong reference while the object
/// is alive, and NULL once it has been destroyed.
typedef struct PaykanObject PaykanWeak;

// -- Object
//
// Root of the class hierarchy.  Every Paykan heap object starts with this
// 16-byte header, so that a PaykanObject* reaches the vtable and the
// object's own reference counts (docs/language/16-memory.md):
//
//   [0] vtable  — method dispatch + type identity (64 bits)
//   [1] strong  — the strong reference count (32 bits): the number of owned
//                 PaykanShared* references.  Above zero while the object is
//                 alive; the destroy runs when it drops to zero.
//   [2] weak    — the weak reference count (32 bits): the number of
//                 PaykanWeak* references.  The memory is freed when both are
//                 zero.
//
// A strong count below PAYKAN_REF_ATOMIC is counted plainly, by the one
// thread the object is on, and one that would reach it panics rather than
// wrap.  From PAYKAN_REF_ATOMIC up it is a cell's or that of an object in an
// `atomic` value, PAYKAN_REF_ATOMIC + n, counted atomically by the
// functions, and PAYKAN_REF_MAX is an immortal object (stdin), which no
// retain or release writes.  The inline fast paths make one compare against
// PAYKAN_REF_ATOMIC whatever the object, and no write from another thread
// moves a count across that boundary.  A weak count that would pass
// PAYKAN_REF_MAX panics.
//
// Every constructor (the runtime's and the generated class constructors)
// initialises `strong` and `weak` to 0: a new object is unowned until it is
// boxed (PaykanShared_new).  An immortal static (a string literal's object)
// has `strong` PAYKAN_REF_MAX from the start.

// A vtable is an array of PaykanMethod, the generic function-pointer type:
// every slot holds a method converted to `void (*)(void)` and is converted
// back to the method's own type before the call (C11 6.3.2.3p8 guarantees
// the round trip).  The runtime's vtables and the generated code's
// (`pkvt_<class>`, in C and in LLVM IR) are all declared this way, so every
// slot is read through its declared type.  The slot numbers below are shared by
// every class: a subclass's vtable starts with its superclass's slots.
typedef void (*PaykanMethod)(void);

enum {
  // Object (every class)
  PAYKAN_SLOT_DESTROY = 0,   // void (*)(PaykanObject *self)
  PAYKAN_SLOT_TO_STRING = 1, // PaykanShared *(*)(PaykanObject *self)
  PAYKAN_SLOT_EQUALS = 2,    // int64_t (*)(PaykanObject *self,
                             //   PaykanShared *other, uint64_t owned)
  PAYKAN_SLOT_WALK = 3,      // void (*)(PaykanObject *self): freezes what
                             //   the object holds (the prototype's
                             //   `atomic`, Paykan_freeze)
  PAYKAN_SLOT_PARENT = 4,    // PaykanMethod *(*)(PaykanObject *self): the
                             //   vtable of the class's superclass
                             //   (Paykan_instance_of)
  PAYKAN_OBJECT_SLOTS = 5,
  // String
  PAYKAN_SLOT_STRING_LENGTH = 5, // int64_t (*)(PaykanObject *self)
  PAYKAN_SLOT_STRING_CONCAT = 6, // void (*)(PaykanObject *self, *other)
  PAYKAN_STRING_SLOTS = 7
};

struct PaykanObject {
  PaykanMethod *vtable; // this class's vtable (PAYKAN_SLOT_*)
  int32_t strong;       // strong reference count (header slot 1)
  int32_t weak;         // weak reference count (header slot 2)
};

/// An immortal object's strong count, and the limit of a weak count.
#define PAYKAN_REF_MAX INT32_MAX
/// Strong counts from here up are not counted plainly (see PaykanObject).
#define PAYKAN_REF_ATOMIC (1 << 30)

PAYKAN_STATIC_ASSERT(sizeof(PaykanObject) == 16,
                     "the object header is a vtable and two 32-bit counts");

/// The vtable of any Paykan object, whatever its struct type: the header's
/// first word, copied out a byte at a time (C11 6.5p7 lets a character type
/// read any object) so that it is never read through an lvalue of another
/// struct type.  The runtime reads every vtable this way.  Not with memcpy:
/// the C of --emit-c includes this header with a native function's C symbol
/// renamed, which may be memcpy (docs/c-backend.md, "Native functions"), so
/// the inline functions here call no C library function.  GCC and Clang
/// make the copy one load.
static inline PaykanMethod *Paykan_vtable_of(const void *obj) {
  PaykanMethod *vtable;
  const unsigned char *from = (const unsigned char *)obj;
  unsigned char *to = (unsigned char *)&vtable;
  for (size_t i = 0; i < sizeof vtable; ++i)
    to[i] = from[i];
  return vtable;
}

// Constructor.  Test-only: generated code constructs `Obj()` through the
// class machinery, never through this symbol.
PaykanObject *PaykanObject_new(void);
/// The walk of an object holding no references: nothing (the prototype).
void PaykanObject_walk(PaykanObject *self);
/// The parent slot of a class whose superclass is `Obj`, the runtime's own
/// classes': `Obj`'s vtable.  `Obj`'s own slot holds it too, never called
/// (Paykan_instance_of stops at `Obj`).
PaykanMethod *PaykanObject_parent(PaykanObject *self);
/// Whether @p obj is one of the class whose vtable is @p vtable or of a
/// subclass of it: a class arm of a `match` (docs/language/08-match.md).
/// It follows the parent slots from the object's vtable up to `Obj`'s, so
/// an object being constructed is one of the classes whose `__init__` has
/// made it one so far.  1 or 0.
int64_t Paykan_instance_of(PaykanObject *obj, PaykanMethod *vtable);
/// `atomic`: @p obj and what it uniquely holds, through its walk
/// slot, become counted atomically (PAYKAN_REF_ATOMIC + 1 each), so any
/// thread may hold them.  Stops the program if something else still holds
/// any of it.
void Paykan_freeze(PaykanObject *obj);
/// Freezes the references the value of PaykanType @p type at @p value holds.
void Paykan_freeze_mem(const void *type, void *value);
/// What a class's walk slot calls for each reference field: freezes
/// @p obj, or in Paykan_moved_unique's walk visits it if @p unique.
void Paykan_walk_child(PaykanObject *obj, int64_t unique);
// The `__deinit__`s of an object being destroyed run between these two
// (Shared.c, "`__deinit__`"): the object can be referred to while they run,
// and what they drop is destroyed where it is dropped.  The second takes
// what the first returned.
int64_t Paykan_deinit_begin(PaykanObject *obj);
void Paykan_deinit_end(PaykanObject *obj, int64_t token);
/// Whether the value @p box, moved out of borrowed storage (#368), is held
/// by nothing else: its count and those of the objects it uniquely holds
/// are 1, stopping at `shared`, `weak` and function values and skipping
/// immortal objects.  NULL (None) is.
int64_t Paykan_moved_unique(PaykanShared *box);
/// Paykan_moved_unique for the value of PaykanType @p type at @p value.
int64_t Paykan_moved_unique_mem(const void *type, void *value);

// Default method implementations.  Every `*_equals` takes `other` as its
// slot does: a box that bit 0 of `owned` says is handed over (released by
// the call) or lent.
void PaykanObject_destroy(PaykanObject *self);
PaykanShared *PaykanObject_toString(PaykanObject *self);
int64_t PaykanObject_equals(PaykanObject *self, PaykanShared *other,
                            uint64_t owned);

// Global vtable instance.
extern PaykanMethod PaykanObject_vtable[PAYKAN_OBJECT_SLOTS];

// -- String
//
// Inherits Object.  The first three vtable slots match Object's layout;
// String-specific slots follow (PAYKAN_SLOT_STRING_*).

struct PaykanString {
  PaykanMethod *vtable; // points to PaykanString_vtable
  int32_t strong;       // object header (see PaykanObject)
  int32_t weak;
  char *data;  // heap-allocated NUL-terminated buffer
  int64_t len; // length in bytes (excludes NUL)
};

// Constructor / destructor.
PaykanString *PaykanString_new(const char *data, int64_t len);
/// A string its holder may change in place, or share with others who may:
/// @p s itself unless it is a literal's static object (immortal: its
/// strong count is PAYKAN_REF_MAX), which every evaluation of the literal
/// names; then a new string of its text, holding the one reference the
/// caller had.  NULL for NULL.
PaykanShared *PaykanString_owned(PaykanShared *s);
PaykanString *PaykanString_from_int(int64_t value);
/// The bits of @p value printed as an unsigned 64-bit integer (`unsigned`).
PaykanString *PaykanString_from_uint(int64_t value);
PaykanString *PaykanString_from_float(double value);
PaykanString *PaykanString_from_bool(int64_t value);
PaykanString *PaykanString_from_char(int8_t c);

// The parses behind Str's `toInt()` & co.: each returns 1 and stores the
// value in *out when the whole string is one, else returns 0 and stores 0
// (the lowering makes the `int?` & co. of the two).
/// A decimal integer: an optional sign and digits, the whole string, no
/// surrounding whitespace, within int64.
int64_t PaykanString_parse_int(PaykanObject *str, int64_t *out);
/// A decimal unsigned integer: digits, the whole string, no sign, no
/// surrounding whitespace, within uint64 (stored as its bits).
int64_t PaykanString_parse_uint(PaykanObject *str, int64_t *out);
/// A floating-point number in C `strtod` syntax, including `nan` and `inf`:
/// the whole string, no leading whitespace, not overflowing or
/// underflowing (a subnormal result is accepted).
int64_t PaykanString_parse_float(PaykanObject *str, double *out);
/// `s.toF32()`: PaykanString_parse_float's value rounded to the nearest f32
/// (C's `(float)strtod`), stored as the f64 slot holds it; an integer text
/// (a sign and digits) is that integer rounded once instead, at any
/// magnitude, as `f32(n)` rounds one.  Refused (0) when finite
/// text rounds to infinity in f32 (from 2^128 - 2^103, the midpoint above
/// FLT_MAX); `inf` and `nan` are kept, and a value below the f32 range is 0
/// or a subnormal.
int64_t PaykanString_parse_f32(PaykanObject *str, double *out);
/// `s.toF16()`: PaykanString_parse_float's value rounded to f16
/// (Paykan_round_f16).  Refused (0) when finite text rounds to infinity in
/// f16 (a magnitude from 65520); `inf` and `nan` are kept, and a value below
/// the f16 range is 0 or a subnormal.
int64_t PaykanString_parse_f16(PaykanObject *str, double *out);
/// Exactly "True" (1) or "False" (0), the spellings `Str<bool>` prints.
int64_t PaykanString_parse_bool(PaykanObject *str, int64_t *out);
int8_t PaykanString_char_at(PaykanObject *self, int64_t idx);

// Method implementations.
void PaykanString_destroy(PaykanObject *self);
PaykanShared *PaykanString_toString(PaykanObject *self);
int64_t PaykanString_equals(PaykanObject *self, PaykanShared *other,
                            uint64_t owned);
int64_t PaykanString_length(PaykanObject *self);
PaykanObject *PaykanString_concat(PaykanObject *self, PaykanObject *other);
void PaykanString_concat_inplace(PaykanObject *self, PaykanObject *other);
// Test-only: generated code subscripts a Str through PaykanString_char_at.
PaykanShared *PaykanString_at(PaykanObject *self, int64_t idx);

// The standard library's ::collections (stdlib/collections.pkn): its string
// functions are built on these, which its natives bind to.  They count
// bytes, as `len()` and `s[i]` do, borrow the strings they are given, and
// take each index as the bits of an `unsigned`, compared as a uint64_t.
/// A new string (owned +1) of the bytes of @p self from @p from up to, not
/// including, @p to.  Panics unless from <= to <= len, printing both as
/// unsigned: `string slice 2..7 out of bounds (len=3)`.
PaykanShared *PaykanString_slice(PaykanObject *self, int64_t from, int64_t to);
/// The first index from @p from on at which @p needle occurs in @p self, or
/// -1 when it occurs at none (or @p from is past the end).  An empty needle
/// occurs at every index up to the length, so it is found at @p from.
int64_t PaykanString_find(PaykanObject *self, PaykanObject *needle,
                          int64_t from);

// Global vtable instance.
extern PaykanMethod PaykanString_vtable[PAYKAN_STRING_SLOTS];

// -- File
//
// The file behind an io::File (stdlib/io.pkn).  It is no object: it has no
// header, nothing counts it, and no vtable names it.  An io::File is a
// struct holding its address as an `int`, the one owner of it, and closes
// it in its `__deinit__`.

/// What a file's stream did last.  C lets a read follow a write on a stream
/// opened for update ("r+", "w+", "a+") only after an fflush, and a write
/// follow a read only after a file positioning call (C11 7.21.5.3); File.c's
/// reads and writes make that call when the stream switches, so a program
/// mixes the two freely.  Generated code never reads it.
typedef enum PaykanFileOp {
  PAYKAN_FILE_OP_NONE = 0, // opened, or positioned since the last read
  PAYKAN_FILE_OP_READ = 1,
  PAYKAN_FILE_OP_WRITE = 2, // its output may still be in C's buffer
} PaykanFileOp;

typedef struct PaykanFile {
  FILE *handle;        // the open C stream
  PaykanFileOp lastOp; // what the stream did last
} PaykanFile;

// The standard library's ::io (stdlib/io.pkn), whose natives bind to these.
// Each takes a file as the `int` an io::File holds, the address of its
// PaykanFile, and changes it: a read or a write moves the stream and sets
// `lastOp`, so ::io declares none of them a `view fn`.  A failure is
// reported as C's errno (Runtime.h, "Errors"): a write returns it, 0 when it
// succeeded; a read returns a fresh Str, or NULL with the errno in `*err`, 0
// there meaning the end of the file.  `err` is an int64_t, the native's
// `inout int`, passed as the address the native ABI gives it.  Reads and
// writes mix in any order (PaykanFileOp): a read after a write first writes
// out what the write left in C's buffer, and fails with the errno when that
// fails.

/// `fopen(path, mode)`: the new file, or 0 with C's errno in `*err`: EINVAL
/// for a path or a mode holding a NUL byte, which fopen would read only up
/// to it.
int64_t Paykan_io_open(PaykanObject *path, PaykanObject *mode, void *err);
/// Closes @p file and frees it: an io::File's `__deinit__`.  The process's
/// stdin (Paykan_io_stdin) stays open.
void Paykan_io_close(int64_t file);
int64_t Paykan_io_write(int64_t file, PaykanObject *str);
PaykanShared *Paykan_io_readln(int64_t file, void *err);
PaykanShared *Paykan_io_readbytes(int64_t file, int64_t n, void *err);
PaykanShared *Paykan_io_read(int64_t file, void *err);
/// The process's stdin: one file, the same for every call, which
/// Paykan_io_close leaves open.  Its reads and writes take a lock of its
/// own: a File is Sendable, so two threads may each hold a File naming it.
int64_t Paykan_io_stdin(void);

// -- Errors
//
// An error is a value of the standard library's ::error, which its Paykan
// code makes; the runtime only says what a C library failure means.

// The codes of the standard library's ::error Code (stdlib/error.pkn), by
// its variants' ordinals: the two must list them in the same order.  Other
// is first, so the zero value, errno 0 and an errno with no code of its own
// are all Other.
enum {
  PAYKAN_ERROR_OTHER = 0,
  PAYKAN_ERROR_NOT_FOUND,
  PAYKAN_ERROR_PERMISSION_DENIED,
  PAYKAN_ERROR_ALREADY_EXISTS,
  PAYKAN_ERROR_INVALID_ARGUMENT,
  PAYKAN_ERROR_IS_A_DIRECTORY,
  PAYKAN_ERROR_NOT_A_DIRECTORY,
  PAYKAN_ERROR_TOO_MANY_OPEN_FILES,
  PAYKAN_ERROR_NO_SPACE,
  PAYKAN_ERROR_READ_ONLY,
  PAYKAN_ERROR_BUSY,
  PAYKAN_ERROR_INTERRUPTED,
  PAYKAN_ERROR_WOULD_BLOCK,
  PAYKAN_ERROR_BROKEN_PIPE,
  PAYKAN_ERROR_TIMED_OUT,
  PAYKAN_ERROR_OUT_OF_MEMORY,
  PAYKAN_ERROR_UNSUPPORTED,
  PAYKAN_ERROR_IO,
  PAYKAN_ERROR_END_OF_FILE,  // a read's, never an errno's
  PAYKAN_ERROR_OUT_OF_RANGE, // an index's, never an errno's
};

/// The ::error Code (its ordinal) of the C `errno` @p err; 0 and an errno
/// with no code of its own are `Other`.
int64_t Paykan_error_code(int64_t err);
/// C's `strerror` text for @p err, as a fresh Str (owned +1), or for 0 and
/// a value outside C's int, which strerror cannot take, `Unknown error
/// <err>` on every platform.
PaykanShared *Paykan_error_text(int64_t err);

// -- Shared: strong and weak references to a PaykanObject
//
// An object carries its own reference counts (the header above): there is
// no separate control block, so a reference is the object's pointer.  The
// runtime keeps the two names apart to say what a pointer holds:
//
//   PaykanObject*  a raw alias, counted nowhere (`self` in a method, a
//                  match-arm binding, a temporary not yet boxed);
//   PaykanShared*  a strong reference, counted in `strong` (a variable, a
//                  field, an argument, a result; NULL for an absent `T?`);
//   PaykanWeak*    a weak reference, counted in `weak` (a `weak` variable or
//                  field, docs/language/16-memory.md).
//
// "Boxing" a raw pointer (PaykanShared_new) is a strong retain: generated
// code that holds an object only as a raw PaykanObject* can always box it
// and get an owned reference to the same object.  When `strong` drops to
// zero the object's destroy runs (it releases what the object holds and
// tears down its non-object resources, and must not free the object) and
// every weak reference to it reads as NULL from then on; the memory is freed
// right after the destroy, or, while weak references remain, by the last
// weak release.

/// A strong (+1) reference to `obj`: `obj` itself, with `strong` incremented.
/// NULL for NULL.
PaykanShared *PaykanShared_new(PaykanObject *obj);

/// Increment the strong count (NULL-safe).
void Paykan_retain(PaykanShared *shared);

/// Decrement the strong count (NULL-safe).  At zero the object's destroy
/// (vtable slot 0) runs, and the object is freed unless weak references to
/// it remain, in which case the last Paykan_weak_release frees it.
/// Destruction is iterative (Shared.c): an object released to zero inside a
/// destroy is deferred and destroyed by the outermost release before it
/// returns, so deep chains are freed in bounded C stack space.
void Paykan_release(PaykanShared *shared);

/// The object a strong reference names: the same pointer (NULL for NULL).
PaykanObject *PaykanShared_get(PaykanShared *shared);

/// Paykan_retain and Paykan_release of the count an in-place read of a
/// buffer takes while its index runs code (ExprEmitter::emitBufferRead):
/// atomic whatever the count's mode (NULL-safe).  A buffer of a function that
/// runs a `parallel for` is read in place by every iteration, and through a
/// `view` parameter by what an iteration calls, with no plain count of its
/// object anywhere; these counts are the only ones taken there, and nothing
/// replaces the buffer while the iterations run, so none of them is the last.
/// The last, on one thread, destroys the object as Paykan_release does.
void Paykan_retain_read(PaykanShared *shared);
void Paykan_release_read(PaykanShared *shared);

/// Destroy and free an object nothing references (`strong` and `weak` both
/// zero): a temporary that was never boxed, such as a string the generated
/// code made and did not keep.  The same as boxing it and releasing that
/// reference.  NULL-safe.
void Paykan_dispose(PaykanObject *obj);

/// A weak reference to the object `shared` names (NULL for NULL): the same
/// pointer, with `weak` incremented.  The strong reference is untouched.
PaykanWeak *Paykan_weak_new(PaykanShared *shared);

/// A strong (+1) reference to the object `weak` names while it is alive
/// (its `strong` count is above zero), NULL once it has been destroyed, or
/// is being destroyed, or for a NULL `weak`.
PaykanShared *Paykan_weak_load(PaykanWeak *weak);

/// Decrement the weak count (NULL-safe).  Frees the object when it was
/// destroyed already and this was the last weak reference to it.
void Paykan_weak_release(PaykanWeak *weak);

// -- Inline fast paths
//
// What Paykan_retain, Paykan_release and PaykanShared_get do in the common
// case, inline: a retain of a count below the limit is an increment, and a
// release that leaves the object alive (its count above one) a decrement.
// Anything else calls the function, which panics at the limit or destroys
// the object, so each does exactly what its function does, at every count.
// The C of --emit-c calls these, the LLVM path emits the same code
// (src/Backends/MLIR/ToLLVM/ToLLVM.cpp), and the runtime calls them
// everywhere but in Shared.c, which defines the functions.  The functions
// above stay the ABI: the JIT's symbol table, compiled code that calls them
// and native code may use either.  Like every inline function here, they
// call no C library function (see Paykan_vtable_of), only runtime functions
// that take a box, which no native function binds.

/// Paykan_retain, inline: a count below the limit (PAYKAN_REF_ATOMIC - 1)
/// is incremented here; the limit and every other kind of count are the
/// function's.
static inline void Paykan_retain_inline(PaykanShared *shared) {
  if (shared) {
    if (shared->strong < PAYKAN_REF_ATOMIC - 1)
      ++shared->strong;
    else
      Paykan_retain(shared);
  }
}

/// Paykan_release, inline while the object stays alive.  A count of
/// PAYKAN_REF_ATOMIC or more is not counted plainly: the function's.
static inline void Paykan_release_inline(PaykanShared *shared) {
  if (shared) {
    if (shared->strong > 1 && shared->strong < PAYKAN_REF_ATOMIC)
      --shared->strong;
    else
      Paykan_release(shared);
  }
}

/// Paykan_retain_inline of a box that is never NULL: the C of --emit-c
/// calls it for a value of a class type that is not optional (a `retain
/// nonnull`, docs/pir.md §6).  With no test for NULL, a compiler sees no
/// path on which the box is NULL, which GCC's -Warray-bounds would follow
/// to a later write into the object.
static inline void Paykan_retain_nonnull_inline(PaykanShared *shared) {
  if (shared->strong < PAYKAN_REF_ATOMIC - 1)
    ++shared->strong;
  else
    Paykan_retain(shared);
}

/// Paykan_release_inline of a box that is never NULL (the value a `retain
/// nonnull` retains).
static inline void Paykan_release_nonnull_inline(PaykanShared *shared) {
  if (shared->strong > 1 && shared->strong < PAYKAN_REF_ATOMIC)
    --shared->strong;
  else
    Paykan_release(shared);
}

/// PaykanString_owned, inline: only an immortal object is the function's (a
/// literal's static string; any other immortal one it gives back).  NULL
/// and every other object are the value themselves, with no call.
static inline PaykanShared *PaykanString_owned_inline(PaykanShared *s) {
  return s && s->strong == PAYKAN_REF_MAX ? PaykanString_owned(s) : s;
}

/// PaykanShared_get, inline: the identity.
static inline PaykanObject *PaykanShared_get_inline(PaykanShared *shared) {
  return shared;
}

// -- Generic native functions
//
// An instance of a generic `native fn` (`native fn get<T>(b: view Obj, i: int)
// -> view T = "..."`, docs/language/03-functions.md) receives a
// PaykanType for each type argument, in order, ahead of its arguments.  A
// parameter typed by a type parameter crosses by address: a `view T` as a
// `const void *` C borrows for the call, an `inout T` as a `void *` C may
// change in place.  A `-> T` result is written to a `void *out` passed after
// the PaykanTypes, a `-> view T` result is returned as a `const void *` into
// a `view` or `inout` argument.  Every other parameter and result crosses as
// it does for a non-generic native function.
//
// A PaykanType describes a value of the type as it is stored: its size and
// alignment, its kind, where it holds references (PaykanShared* boxes),
// which a copy retains and a drop releases, and how storage that was never
// set, all zero bytes, differs from every value.  The compiler emits one
// per type, as constant data; the kind codes must match
// paykan::names::NativeTypeKind in include/Names.h.
//
// All zero bytes is a value of most types: 0, 0.0, False, char 0, None, an
// enum's first variant, and a tuple, a struct or a tagged union's first
// variant whose fields' zero bytes are values.  It is no value of a
// reference that may not be None (a class, Str, Obj), of a function value
// (its code word, the address of its code, is 0 only in None), or of a
// tuple, a struct or a tagged union's first variant with a field of such a
// type.  For one of those the PaykanType lists `nunset` words of the value,
// each 8 bytes at a byte offset, that are all 0 only in storage never set:
// every value has one of them nonzero.  For a reference or a function value
// it is the reference or the code word; for a tuple or a struct, those of
// one field whose zero bytes are no value; for a tagged union, the tag and
// then those of its first variant's fields (a value of another variant has
// a nonzero tag).  A type whose zero bytes are a value lists none.

typedef enum PaykanTypeKind {
  PAYKAN_KIND_INT = 0,      // int64_t (also enum values)
  PAYKAN_KIND_FLOAT = 1,    // double
  PAYKAN_KIND_BOOL = 2,     // bool
  PAYKAN_KIND_CHAR = 3,     // int8_t
  PAYKAN_KIND_OBJECT = 4,   // PaykanShared*, never NULL
  PAYKAN_KIND_OPTIONAL = 5, // PaykanShared*, NULL for None; an inline one
                            // (int? ...) is a bool presence flag and then
                            // its payload
  PAYKAN_KIND_TUPLE = 6,    // its elements in place ("Tuples", below)
  PAYKAN_KIND_STRUCT = 7,   // a struct's fields in place, with their names:
                            // only in a layout ("Structs", below), never
                            // the kind of a PaykanType (a struct's is TUPLE)
  PAYKAN_KIND_UINT = 8,     // uint64_t (`unsigned`); the narrower sized
                            // integers and floats are INT and FLOAT
  PAYKAN_KIND_ENUM = 9,     // an enum's tag, an int64_t, and a tagged
                            // union's variants' fields after it: only in a
                            // layout ("Enums", below), never the kind of a
                            // PaykanType (an enum's is INT, a union's TUPLE)
  PAYKAN_KIND_CUSTOM = 10,  // a struct or an enum that writes its own
                            // `equals` or `toString`: only in a layout
                            // ("Tuples", below)
  PAYKAN_KIND_ARRAY = 11,   // a fixed-size array's elements in place: only
                            // in a layout ("Tuples", below)
} PaykanTypeKind;

/// Followed in memory by `nrefs` int64_t words, one per reference: its byte
/// offset in the value << 2, | 1 if it may be NULL, | 2 if it is no unique
/// reference, a `shared` one, a handle or a function value's closure
/// (PaykanType_ref, PaykanType_refOffset); then by `nunset` words, the byte
/// offsets of the words that are all 0 only in storage never set
/// (PaykanType_unset).
typedef struct PaykanType {
  int64_t size;   ///< bytes of a value
  int64_t align;  ///< its alignment
  int64_t kind;   ///< PaykanTypeKind
  int64_t nrefs;  ///< references in a value
  int64_t nunset; ///< words telling storage never set; 0: zeros are a value
} PaykanType;

/// The word of the @p k-th reference of a @p type value.
static inline int64_t PaykanType_ref(const PaykanType *type, int64_t k) {
  return ((const int64_t *)(type + 1))[k];
}

/// The byte offset of the reference a PaykanType_ref @p word describes.
static inline int64_t PaykanType_refOffset(int64_t word) { return word >> 2; }

/// The byte offset of the @p k-th word that tells a @p type value from
/// storage never set.
static inline int64_t PaykanType_unset(const PaykanType *type, int64_t k) {
  return ((const int64_t *)(type + 1))[type->nrefs + k];
}

/// Make @p dst (uninitialised storage for a @p type value) a copy of the
/// value at @p src, retaining the references it holds.
void PaykanType_copy(const PaykanType *type, void *dst, const void *src);
/// Release the references the @p type value at @p value holds; the storage
/// is then uninitialised.
void PaykanType_drop(const PaykanType *type, void *value);
/// True if @p value is storage that was never set: @p type has words that
/// tell it (`nunset`), and they are all 0 there.  Never for a type whose
/// zero bytes are a value.
int PaykanType_isUnset(const PaykanType *type, const void *value);

// -- Tuples
//
// A tuple is a value held in place: its elements laid out like a C struct's
// fields, a reference element as its PaykanShared* box.  The compiler copies
// and releases one inline; rendering and comparing one go through the
// tuple's layout, constant data the compiler emits per tuple type, int64_t
// words: the element count, then for each element its PaykanTypeKind, its
// byte offset, and
//   - for an OPTIONAL, the kind of its payload: OBJECT for a box (NULL for
//     None), or that of an inline optional's payload, which follows its
//     bool presence flag at the payload's alignment (1 for a bool or char,
//     8 for an int or float); for an optional tuple or struct, TUPLE or
//     STRUCT, then a whole entry for the value (its kind, its offset in the
//     enclosing value, its layout), the bool presence flag at the
//     OPTIONAL's own offset;
//   - for a TUPLE, the nested tuple's layout (offsets within it);
//   - for a CUSTOM, a struct or an enum that writes its own `equals` or
//     `toString` (Equatable, Showable): its index k in the function table
//     its caller passes (`fns`), a word that is 1 when it writes `equals`
//     (fns[2k], a PaykanOwnEqualsFn) and one that is 1 when it writes
//     `toString` (fns[2k + 1], a PaykanOwnToStringFn), then a whole entry for
//     the value, which shows or compares what it does not write;
//   - for an ARRAY, a fixed-size array: its length, the bytes from one
//     element to the next, then a whole entry for an element, its offset
//     within the element.
// A caller passes the functions its layout's CUSTOM entries name, each slot
// the use does not call NULL, or NULL for a layout without one.

/// A function of a table a layout's CUSTOM entries name: a PaykanOwnEqualsFn
/// or a PaykanOwnToStringFn.
typedef void (*PaykanSlotFn)(void);
/// A type's own `equals`, lent the two values in place: nonzero when equal.
typedef int64_t (*PaykanOwnEqualsFn)(const void *a, const void *b);
/// A type's own `toString`, lent the value in place: a +1 Str.
typedef PaykanShared *(*PaykanOwnToStringFn)(const void *value);

/// The text of the tuple at @p value, `(1, a)`: each element as `print`
/// shows it, None for an absent optional.  A new string.
PaykanString *PaykanTuple_toString(const void *value, const int64_t *layout,
                                   const PaykanSlotFn *fns);
/// Whether the tuples at @p a and @p b are equal: element by element,
/// floats by IEEE 754 `==`, references by their `equals` (two None equal).
int64_t PaykanTuple_equals(const void *a, const void *b, const int64_t *layout,
                           const PaykanSlotFn *fns);

// -- Structs
//
// A struct (docs/language/11-structs.md) is a value held in place like a
// tuple, with a name and named fields.  Its layout is a tuple's with the
// names in it: the field count, the struct's name, then for each field its
// name and the words a tuple element has (the kind and the byte offset, then
// an OPTIONAL's payload kind or a nested TUPLE's layout).  A name is its byte
// length in one word, then its bytes packed eight to a word, the first byte
// in the lowest eight bits.  A struct nested in a tuple or in another struct
// is an element of kind STRUCT: its kind and offset, then its own layout.

/// The text of the struct at @p value, `Point(x: 1, y: 2)`: its name, then
/// each field's name and value as `print` shows it.  A new string.
PaykanString *PaykanStruct_toString(const void *value, const int64_t *layout,
                                    const PaykanSlotFn *fns);
/// Whether the structs at @p a and @p b are equal: field by field, as
/// PaykanTuple_equals compares elements.
int64_t PaykanStruct_equals(const void *a, const void *b, const int64_t *layout,
                            const PaykanSlotFn *fns);

// -- Enums
//
// An enum (docs/language/07-enums.md) is its tag, the variant's index, an
// int64_t; a tagged union's (`enum E { A, B(x: int) }`) is followed in place
// by each variant's fields, a struct, at its offset, all zeros but the
// current variant's.  Its layout: the variant count, then for each variant
// its name, a word that is 1 when it has fields, and then the byte offset
// of its fields in the value and their struct's layout (named for the
// variant).  An enum nested in a tuple or a struct is an element of kind
// ENUM: its kind and offset, then its layout; an optional one is an OPTIONAL
// whose payload kind is ENUM, followed by a whole ENUM entry for the value,
// as an optional struct's is.

/// The text of the enum at @p value: its variant's name, `North`, or for a
/// variant with fields its name and theirs, `Move(x: 1, y: 2)`.  A new
/// string.
PaykanString *PaykanEnum_toString(const void *value, const int64_t *layout,
                                  const PaykanSlotFn *fns);
/// Whether the enums at @p a and @p b are equal: the same variant, with
/// equal fields (compared as PaykanStruct_equals does).
int64_t PaykanEnum_equals(const void *a, const void *b, const int64_t *layout,
                          const PaykanSlotFn *fns);

// -- Atomic cell (the concurrency prototype, docs/design/concurrency.md)
//
// `atomic T`, T a number, `bool` or `char`: one heap cell holding 64 bits
// (an integer, or a double's bits) that any thread reads and changes by
// atomic operations; a copy of the variable is another handle to the cell.
// The prototype never counts a cell: it is immortal (its strong count is
// its count atomic (PAYKAN_REF_ATOMIC + n), so a handle crosses threads
// and the last one frees it.  All operations are sequentially consistent.

/// The kind of value a cell holds, for its text and a float's rounding.
enum PaykanAtomicKind {
  PAYKAN_ATOMIC_INT = 0,
  PAYKAN_ATOMIC_UINT = 1,
  PAYKAN_ATOMIC_BOOL = 2,
  PAYKAN_ATOMIC_CHAR = 3,
  PAYKAN_ATOMIC_I8 = 4, // these six: an add wraps to the width in the cell
  PAYKAN_ATOMIC_I16 = 5,
  PAYKAN_ATOMIC_I32 = 6,
  PAYKAN_ATOMIC_U8 = 7,
  PAYKAN_ATOMIC_U16 = 8,
  PAYKAN_ATOMIC_U32 = 9,
  PAYKAN_ATOMIC_F64 = 16, // this and above: a double's bits
  PAYKAN_ATOMIC_F32 = 17,
  PAYKAN_ATOMIC_F16 = 18,
};

/// A new cell holding the integer @p value, as an owned box.
PaykanShared *PaykanAtomic_new(int64_t value, int64_t kind);
/// The cell's value, read atomically.
int64_t PaykanAtomic_load(PaykanObject *cell);
/// Stores @p value in the cell atomically.
void PaykanAtomic_store(PaykanObject *cell, int64_t value);
/// Adds @p delta to the cell's value atomically; the value found.
int64_t PaykanAtomic_add(PaykanObject *cell, int64_t delta);
/// Stores @p value; the value found.
int64_t PaykanAtomic_exchange(PaykanObject *cell, int64_t value);
/// Stores @p desired when the cell holds @p expected; whether it did.
/// Stores @p desired when the cell holds *@p expected, and otherwise writes
/// the value found into *@p expected.  1 when it stored.
int64_t PaykanAtomic_compare_exchange(PaykanObject *cell, int64_t *expected,
                                      int64_t desired);
/// The same on a cell holding a float, rounded to its kind (f32, f16) on
/// every store; a compare is of the bits.  `fadd` is a compare-and-swap
/// loop.
PaykanShared *PaykanAtomic_fnew(double value, int64_t kind);
double PaykanAtomic_fload(PaykanObject *cell);
void PaykanAtomic_fstore(PaykanObject *cell, double value);
double PaykanAtomic_fadd(PaykanObject *cell, double delta);
double PaykanAtomic_fexchange(PaykanObject *cell, double value);
int64_t PaykanAtomic_fcompare_exchange(PaykanObject *cell, double *expected,
                                       double desired);

/// `[atomic T; n]`: one object of @p len atomic elements, all zero, used by
/// element (docs/design/concurrency.md, "`atomic`").  An index out of range
/// stops the program.
PaykanShared *PaykanAtomicArray_new(int64_t len, int64_t kind);
PaykanShared *PaykanAtomicArray_clone(PaykanObject *array);
int64_t PaykanAtomicArray_load(PaykanObject *array, int64_t i);
void PaykanAtomicArray_store(PaykanObject *array, int64_t i, int64_t value);
int64_t PaykanAtomicArray_add(PaykanObject *array, int64_t i, int64_t delta);
int64_t PaykanAtomicArray_exchange(PaykanObject *array, int64_t i,
                                   int64_t value);
int64_t PaykanAtomicArray_compare_exchange(PaykanObject *array, int64_t i,
                                           int64_t *expected, int64_t desired);
double PaykanAtomicArray_fload(PaykanObject *array, int64_t i);
void PaykanAtomicArray_fstore(PaykanObject *array, int64_t i, double value);
double PaykanAtomicArray_fadd(PaykanObject *array, int64_t i, double delta);
double PaykanAtomicArray_fexchange(PaykanObject *array, int64_t i,
                                   double value);
int64_t PaykanAtomicArray_fcompare_exchange(PaykanObject *array, int64_t i,
                                            double *expected, double desired);

// -- Mutex (the concurrency prototype, docs/design/concurrency.md)
//
// `mutex T`: one heap cell holding an object's box behind a mutex, reached
// only in `lock` blocks.  Immortal, as an atomic cell is (src/Runtime/
// Mutex.c).

/// A new cell holding @p payload (an owned box the cell takes), as an
/// owned box.
PaykanShared *PaykanMutex_new(PaykanShared *payload);
/// Takes the cell's mutex; the address of its payload slot (a box).  Panics
/// ("lock taken twice") when the thread holds this cell's mutex already.
void *PaykanMutex_lock(PaykanObject *cell);
/// Releases the cell's mutex.
void PaykanMutex_unlock(PaykanObject *cell);

// -- Buffer
//
// The storage of the standard library's memory::Buffer<T>: `len` live values
// of a PaykanType `type`, `cap` of them allocated, reached through generic
// native functions (above).  A function is passed the buffer as its object
// (a `view Obj`), or one that changes it as the address of its box (an
// `inout Obj`).  They are declared with the C types the backends give a
// native function's parameters: `void *` for a PaykanType and any other
// address.  An index or a count is the program's `unsigned` in an int64_t,
// so one of 2^63 or more is negative here.  A new value is all zero bytes:
// 0, False or None, or for a type whose zero bytes are no value (above),
// storage never set.  Destroying the buffer drops the values.  An index out
// of bounds, a count the memory is not there for (2^63 or more never is),
// shrinking by more than len and reading a value never set panic, with the
// index or count printed unsigned.
//
// The compiler knows a buffer's type where it calls these, so it emits the
// ones that read, store or exchange a value, pop the last or add a slot
// there is room for in place (src/Lowering, emitBufferNative): the layout
// below, the panics' texts and what each function does to a value's
// references are its to keep to.  A value that is overwritten or dropped
// has left the buffer when it is let go, here and there.

typedef struct PaykanBuffer {
  PaykanMethod *vtable; // points to PaykanBuffer_vtable
  int32_t strong;       // object header (see PaykanObject)
  int32_t weak;
  const PaykanType *type; // of the values (the compiler's constant data)
  unsigned char *data;    // cap values of type->size bytes
  int64_t len;            // live values
  int64_t cap;            // allocated values
} PaykanBuffer;

extern PaykanMethod PaykanBuffer_vtable[PAYKAN_OBJECT_SLOTS];

/// The capacity a buffer never shrinks below on its own.  A shrink halves
/// the allocation once at most a quarter of it is in use, down to this (the
/// lowering's shrink in place leaves that case to PaykanBuffer_shrink).
#define PAYKAN_BUFFER_MIN_CAP 8

PaykanShared *PaykanBuffer_new(void *t, int64_t n); // owned box
int64_t PaykanBuffer_len(void *t, PaykanObject *b);
/// PaykanBuffer_len's body, which the backends read in place: the C path
/// calls this, the LLVM path loads `len` itself (ToLLVM.cpp).
static inline int64_t PaykanBuffer_len_inline(void *t, PaykanObject *b) {
  (void)t;
  return ((const PaykanBuffer *)b)->len;
}
/// The address of value @p i, valid until the buffer next changes.
void *PaykanBuffer_get(void *t, PaykanObject *b, int64_t i);
/// Copy value @p i to @p out (uninitialised), retaining its references.
void PaykanBuffer_copy(void *t, void *out, PaykanObject *b, int64_t i);
/// 1 when value @p i is in range and set (a slot of a type whose zero bytes
/// are no value is unset until stored: PaykanType_isUnset), else 0: what a
/// checked read tests first.
int64_t PaykanBuffer_isSet(void *t, PaykanObject *b, int64_t i);
void PaykanBuffer_set(void *t, void *b, int64_t i, void *v);
/// Move the last value to @p out (uninitialised), with the references it
/// owns, none retained or released, and drop its slot, as PaykanBuffer_shrink
/// by 1 does.  It panics as PaykanBuffer_get of that value does: on an empty
/// buffer (the index it prints is the one before 0) or a value never set.
void PaykanBuffer_pop(void *t, void *out, void *b);
/// Values @p i and @p j trade places, each with the references it owns.
void PaykanBuffer_swap(void *t, void *b, int64_t i, int64_t j);
void PaykanBuffer_reserve(void *t, void *b, int64_t n);
void PaykanBuffer_grow(void *t, void *b, int64_t by);
void PaykanBuffer_shrink(void *t, void *b, int64_t by);
/// `mem::swap<T>`: the values of type @p t at @p a and @p b trade places,
/// each with the references it owns (none is retained or released).
void Paykan_mem_swap(void *t, void *a, void *b);
/// The value at @p slot, moved to @p out; @p slot holds zeros.
/// (The compiler emits both in place where it knows the type, as it does
/// the Buffer functions: src/Lowering, emitMoveNative.)
void Paykan_mem_move_out(void *t, void *out, void *slot);
/// PaykanBuffer_grow and PaykanBuffer_reserve that report a failure
/// instead of panicking: 0, or ENOMEM (the memory, or the size, is not
/// there) with the buffer unchanged.  The standard library's memory::Buffer
/// turns it into a Status.
int64_t PaykanBuffer_tryGrow(void *t, void *b, int64_t by);
int64_t PaykanBuffer_tryReserve(void *t, void *b, int64_t n);

// -- Hash: the builtin `Hashable` trait's `hash()` of the scalars and Str
//
// The same value always hashes the same within and across runs, on every
// backend; values that are `==` hash alike.  The bits are well mixed, so a
// table may index by the low bits of a hash.

/// `n.hash()` of an int, and of a bool (0 or 1) or char (its code).
int64_t PaykanInt_hash(int64_t n);
/// `s.hash()` of a Str: of its bytes.
int64_t PaykanString_hash(PaykanObject *self);

// -- Runtime panics

/// Print a diagnostic and abort: the lowering's trap target for integer `/`
/// and `%` by zero.
PAYKAN_NORETURN void Paykan_panic_div_by_zero(void);

/// Print a diagnostic and abort: the trap target for `INT64_MIN / -1`, whose
/// quotient is not representable (the hardware divide would raise SIGFPE).
PAYKAN_NORETURN void Paykan_panic_div_overflow(void);

/// Print a diagnostic naming @p value and abort: `int<float>(value)` with a
/// NaN, an infinity, or a value outside the int64 range (the lowering guards
/// the conversion and calls this instead of performing it).
PAYKAN_NORETURN void Paykan_panic_float_to_int(double value);

/// Print a diagnostic naming @p value and abort: `char<int>(value)` outside
/// the char range 0..255.
PAYKAN_NORETURN void Paykan_panic_int_to_char(int64_t value);

/// Paykan_panic_int_to_char for `char<S>(value)` from an integer type other
/// than `int`, the one named by the @p len bytes at @p source
/// (`char<i32>(300)`); @p value is printed unsigned when @p isUnsigned is
/// nonzero (`char<unsigned>(18446744073709551615)`).
PAYKAN_NORETURN void Paykan_panic_to_char(int64_t value, int64_t isUnsigned,
                                          const char *source, int64_t len);

/// Paykan_panic_float_to_int for a conversion to the integer type named by
/// the @p len bytes at @p target (`i8<float>(value)`, ...).
PAYKAN_NORETURN void
Paykan_panic_float_to_type(double value, const char *target, int64_t len);

// -- Sized numeric types (docs/design/sized-types.md)

/// @p value rounded to the nearest binary16 (`f16`) value, ties to even:
/// subnormals are kept, and a magnitude of 65520 or more becomes infinity.
double Paykan_round_f16(double value);

/// @p value, an `int`, rounded once to the nearest f32 (ties to even), as the
/// f64 slot holds it: `f32<int>`.  Every int64 is within the f32 range.
double Paykan_int_to_f32(int64_t value);
/// Paykan_int_to_f32 for an `unsigned`, whose value is the uint64 with the
/// bits of @p bits: `f32<unsigned>`.
double Paykan_uint_to_f32(int64_t bits);

/// Print a diagnostic naming @p index and @p len and abort: a fixed-size
/// array's element read or written at an index outside 0..len-1.
PAYKAN_NORETURN void Paykan_panic_index(int64_t index, int64_t len);
/// Print a diagnostic naming @p index (unsigned, as PaykanBuffer_get prints
/// it) and @p len and abort: a buffer's element read in place by the
/// generated code (the concurrency prototype) at an index outside 0..len-1.
PAYKAN_NORETURN void Paykan_panic_buffer_index(int64_t index, int64_t len);
/// A read of a buffer's value that was never set (PaykanBuffer_get, and the
/// read the lowering emits in place of calling it).
PAYKAN_NORETURN void Paykan_panic_buffer_unset(int64_t index);

/// Print a diagnostic and abort: a `for` loop whose step, computed when the
/// loop starts, is 0 (a constant 0 is a compile error).
PAYKAN_NORETURN void Paykan_panic_for_step(void);

/// Print a diagnostic naming the pure virtual method @p method (@p
/// method_len bytes) of the class @p cls (@p cls_len bytes) and abort: the
/// body of a pure virtual method's function, its vtable slot's target until
/// a subclass implements it.  No object of an abstract class exists, so only
/// a broken program reaches it.
PAYKAN_NORETURN void Paykan_panic_pure_virtual(const char *cls, int64_t cls_len,
                                               const char *method,
                                               int64_t method_len);

/// Print `paykan: <message>` and abort: the standard library's `native fn`
/// for a broken precondition (`pop` on an empty list, say).
PAYKAN_NORETURN void Paykan_panic_message(PaykanObject *message);
/// A value moved out of the borrowed storage @p place (its text) is still
/// held by something else (#368).
PAYKAN_NORETURN void Paykan_panic_moved(const char *place);
/// Paykan_panic_message as a generic `native fn` with a result of type @p t
/// (`-> T`), for where the program needs a value: it never stores one.
PAYKAN_NORETURN void Paykan_panic_value(void *t, void *out,
                                        PaykanObject *message);
/// A generic `native fn` with a borrowed result (`-> view T`) of @p owner,
/// for the path of a `view fn` that has just panicked and still needs a
/// `view` of part of `self` to return: reaching it is a bug, so it aborts.
PAYKAN_NORETURN void *Paykan_unreachable_view(void *t, PaykanObject *owner);

// -- I/O builtins

/// Print one object (via toString) to stdout, without a newline.
void Paykan_print(PaykanObject *obj);

/// Print one object (via toString) to stdout, followed by a newline.
void Paykan_println(PaykanObject *obj);

/// Print one object (via toString) to stderr, without a newline.
void Paykan_printerr(PaykanObject *obj);

/// Print one object (via toString) to stderr, followed by a newline.
void Paykan_printerrln(PaykanObject *obj);

/// Flush stdout.  Not reachable from the language (no `flush()` builtin);
/// for programs that embed the runtime.
void Paykan_flush(void);

// -- Program arguments
//
// `fn main(args: view [Str])` is passed a slice of the program's arguments:
// one string per argv entry, or none for a program the plugin host runs
// with no arguments (it starts it with one empty argv[0], as not every
// system starts a program with argc == 0, and says so in a private
// environment variable).  The entry point makes them before main runs and
// drops them after it returns.

/// The boxed strings of argv, @p *count of them.
PaykanShared **Paykan_args_new(int argc, char **argv, int64_t *count);
/// Release the @p count strings and the slice itself.
void Paykan_args_free(PaykanShared **args, int64_t count);

// -- Stack guard
//
// A call that goes too deep -- an endless recursion, or a recursion whose
// base case the program never reaches -- touches the page under the stack,
// and the system faults it: without this the program dies with nothing
// printed.  The entry point installs a handler before `main` runs, on the
// one thread the runtime has; it writes one line for a fault in or just
// below the stack and lets the program die of the signal as it would have,
// so the exit status is the same and a fault anywhere else says nothing
// extra.  A sanitizer reports the overflow itself, so this is a no-op in a
// sanitized build, as it is on a system with no sigaltstack.

/// Install the handler, once; a second call does nothing.
void Paykan_stack_guard_install(void);

// -- Pluggable heap allocator
//
// Every heap allocation of the runtime and of generated code (object structs
// are allocated through the `Paykan_malloc` symbol) goes through these
// functions, which dispatch to one of two back-ends: passthrough (libc, the
// default) or tracking, which counts every live block so a leak check can
// assert that a program frees everything it allocates:
//
//       Paykan_heap_set_tracking(1);
//       Paykan_heap_reset();
//       <run program>
//       assert(Paykan_heap_live_blocks() == 0);   // no leaks
//
// The back-end is selected once at start-up (--track-heap in the driver, or
// the test harness), before any allocation.  What is static (a string
// literal's object, Stdin) never passes through here.
//
// An allocation never returns NULL: when the memory is not there the program
// panics (`paykan: out of memory allocating <size> bytes`, after flushing
// stdout like every panic).  Generated code uses the block unchecked.  The
// runtime's own callers that report running out of memory instead
// (memory::Buffer's OutOfMemory, an io::File read's) allocate through
// internal functions that return NULL (RuntimeInternal.h).

typedef struct PaykanHeapStats {
  int64_t liveBlocks;    // currently-allocated blocks (alloc - free)
  int64_t liveBytes;     // currently-allocated payload bytes
  int64_t totalAllocs;   // cumulative successful allocations
  int64_t totalFrees;    // cumulative frees of non-NULL pointers
  int64_t totalReallocs; // cumulative Paykan_realloc calls (incl. NULL ptr)
  int64_t peakBytes;     // high-water mark of liveBytes
} PaykanHeapStats;

/// Allocate `size` bytes (a block of its own for 0 too), or panic when the
/// memory is not there.
PAYKAN_MALLOC void *Paykan_malloc(size_t size);

/// Resize a block previously returned by Paykan_malloc/Paykan_realloc to
/// `size` bytes, or panic when the memory is not there.  Passing NULL
/// behaves like Paykan_malloc.
void *Paykan_realloc(void *ptr, size_t size);

/// Free a block previously returned by Paykan_malloc/Paykan_realloc.
/// Passing NULL is a no-op.
void Paykan_free(void *ptr);

// -- Back-end selection

/// Select the allocator back-end.  Pass non-zero to enable the tracking
/// allocator, zero to use the plain passthrough allocator (the default).
/// Call this once at start-up, before any allocation, so that every pointer is
/// allocated and freed by the same back-end.
void Paykan_heap_set_tracking(int enable);

/// Returns non-zero if the tracking back-end is currently selected.
int Paykan_heap_tracking_enabled(void);

// -- Test / diagnostic hooks (meaningful only while tracking is enabled)

/// Reset all counters to zero.  Call immediately before running a program
/// whose allocations you want to measure in isolation.
void Paykan_heap_reset(void);

/// Convenience: number of blocks currently live (alloc - free).
/// This is the value a leak check asserts to be zero after a clean run.
int64_t Paykan_heap_live_blocks(void);

/// Convenience: number of payload bytes currently live.
int64_t Paykan_heap_live_bytes(void);

/// Number of Paykan_realloc calls since the last reset (e.g. to check that a
/// container's resize policy is amortised).
int64_t Paykan_heap_total_reallocs(void);

/// Number of blocks allocated since the last reset, freed or not (e.g. to
/// check that an operation grows a block instead of allocating another).
int64_t Paykan_heap_total_allocs(void);

/// The most payload bytes live at once since the last reset (e.g. to check
/// that an operation allocates no more than it needs).
int64_t Paykan_heap_peak_bytes(void);

/// Fail, as when the memory is not there, every allocation and growth that
/// would take the live payload bytes past @p bytes; 0 (the start-up value)
/// for no limit.  It outlasts a reset (e.g. to make a read of a file run out
/// of memory partway).
void Paykan_heap_set_limit(int64_t bytes);

/// Print the current heap statistics to stderr (a leak warning is appended if
/// any blocks remain live), after flushing stdout, so that they follow what
/// the program printed.  If tracking is disabled, prints a notice instead.
void Paykan_heap_dump(void);

// Every object struct starts with PaykanObject's header (the vtable, then the
// strong and the weak count), so a pointer to it can be converted to and used
// as a PaykanObject * (docs/c-backend.md, "Target assumptions").
#define PAYKAN_CHECK_HEADER(T)                                                 \
  PAYKAN_STATIC_ASSERT(offsetof(T, vtable) == 0 &&                             \
                           offsetof(T, strong) ==                              \
                               offsetof(PaykanObject, strong) &&               \
                           offsetof(T, weak) == offsetof(PaykanObject, weak),  \
                       #T " must start with the object header")
PAYKAN_CHECK_HEADER(PaykanString);
PAYKAN_CHECK_HEADER(PaykanBuffer);
#undef PAYKAN_CHECK_HEADER

#ifdef __cplusplus
}

namespace paykan {
/// PAYKAN_RUNTIME_ABI_VERSION for C++ callers (the backends, the .pkm host
/// identity).
inline constexpr uint32_t kRuntimeABIVersion = PAYKAN_RUNTIME_ABI_VERSION;
} // namespace paykan
#endif

#endif // PAYKAN_RUNTIME_H
