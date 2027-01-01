// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
//
// The AST interchange format (paykan/ast/Interchange.h,
// docs/plugins/ast-format.md):
//   - the round trip over the whole samples corpus: the recursive-descent
//     frontend's AST, written and read back, is the same AST (its --dump-ast
//     text, and its interchange text, are identical);
//   - the reader rejects every malformed input with a positioned message.

#include <gtest/gtest.h>

#include <unistd.h>

#include "ASTPrinter.h"
#include "ParserDriver.h"
#include "Sema.h"
#include "paykan/ast/Interchange.h"
#include "paykan/pkm/Templates.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#ifndef PAYKAN_SAMPLES_DIR
#error "PAYKAN_SAMPLES_DIR must be defined via CMake compile definition"
#endif

namespace {

using namespace paykan;
namespace ic = paykan::ast::interchange;

std::string dump(ast::TranslationUnit *tu) {
  std::ostringstream os;
  ast::ASTPrinter printer(os);
  printer.visit(tu);
  return os.str();
}

// The format version is the release's, so the texts below spell it `1`: it
// is the real version (kVersion) where read() and write() see the text, and
// `1` again in what they return.  WritesTheDocumentedForm checks the real
// header.
const std::string kVersion = versionString(ic::kFormatVersion);
const std::string kSpelled = "(paykan-ast 1";
const std::string kReal = "(paykan-ast " + kVersion;

std::string replaceAll(std::string s, const std::string &from,
                       const std::string &to) {
  for (size_t at = s.find(from); at != std::string::npos;
       at = s.find(from, at + to.size()))
    s.replace(at, from.size(), to);
  return s;
}

std::string writeReal(const ast::TranslationUnit &tu) {
  std::ostringstream os;
  std::string error;
  EXPECT_TRUE(ic::write(tu, os, error)) << error;
  return os.str();
}

std::string write(const ast::TranslationUnit &tu) {
  return replaceAll(writeReal(tu), kReal, kSpelled);
}

/// A position "1:<column>:" past the version on the first line, in the
/// spelled text's columns.
std::string spelledColumns(const std::string &error) {
  const size_t shift = kVersion.size() - 1;
  const size_t afterVersion = kSpelled.size() + 1; // column after `1`
  if (!error.starts_with("1:"))
    return error;
  size_t end = error.find(':', 2);
  if (end == std::string::npos)
    return error;
  size_t column = std::stoul(error.substr(2, end - 2));
  if (column > afterVersion)
    column -= shift;
  return "1:" + std::to_string(column) + error.substr(end);
}

/// read() of @p text: the unit, or null with @p error.
ast::TranslationUnit *read(const std::string &text, ast::ASTContext &ctx,
                           std::string &error) {
  ic::ReadError err;
  std::string real = text;
  if (real.starts_with(kSpelled + " ") || real.starts_with(kSpelled + "\n"))
    real.replace(0, kSpelled.size(), kReal);
  ast::TranslationUnit *tu = ic::read(real, ctx, err);
  error = real == text ? err.str() : spelledColumns(err.str());
  error = replaceAll(error, "version " + kVersion, "version 1");
  return tu;
}

std::vector<std::filesystem::path> corpus() {
  std::vector<std::filesystem::path> files;
  for (const auto &e :
       std::filesystem::recursive_directory_iterator(PAYKAN_SAMPLES_DIR))
    if (e.path().extension() == ".pkn")
      files.push_back(e.path());
  std::sort(files.begin(), files.end());
  return files;
}

TEST(ASTInterchange, RoundTripsTheSamplesCorpus) {
  unsigned roundTripped = 0;
  for (const auto &file : corpus()) {
    parser::ParserDriver driver("recursive-descent");
    std::ostringstream quiet;
    sema::DiagEngine diag(quiet);
    driver.setDiagEngine(&diag);
    if (driver.parseFile(file.string()) != 0)
      continue; // a syntax-error sample has no AST to carry
    std::string text = write(*driver.getRoot());
    ast::ASTContext ctx;
    std::string error;
    ast::TranslationUnit *back = read(text, ctx, error);
    ASSERT_NE(back, nullptr) << file << ": " << error << "\n" << text;
    EXPECT_EQ(dump(back), dump(driver.getRoot())) << file;
    EXPECT_EQ(write(*back), text) << file;
    ++roundTripped;
  }
  EXPECT_GT(roundTripped, 80u);
}

TEST(ASTInterchange, WritesTheDocumentedForm) {
  parser::ParserDriver driver("recursive-descent");
  auto path = std::filesystem::temp_directory_path() /
              ("paykan_interchange_" + std::to_string(::getpid()) + ".pkn");
  {
    std::ofstream(path) << "fn main() -> int {\n  return 0;\n}\n";
  }
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  EXPECT_EQ(writeReal(*driver.getRoot()),
            kReal + "\n"
                    "  (unit @1:1-3:2\n"
                    "    (fn @1:1-3:2 \"main\"\n"
                    "      (type-params)\n"
                    "      (params)\n"
                    "      (named-type \"int\")\n"
                    "      (block @1:19-1:19\n"
                    "        (return @2:3-2:12\n"
                    "          (int @2:10-2:11 0))))))\n");
}

// Everything the reader builds: names resolve like the recursive-descent
// frontend's types, strings and numbers decode, comments are skipped.
TEST(ASTInterchange, ReadsEveryNode) {
  const std::string text = R"((paykan-ast 1 ; a comment
  (unit @1:1-9:9
    (import @1:1-1:9 false "a::b" (module "m" "") (module "n" "alias"))
    (import true "" (module "io" ""))
    (enum @2:1-2:9 "Color" "Red" "Green")
    (class @3:1-3:9 "Box" "" (type-params "T")
      (fields (var "item" (named-type "T") _))
      (methods (fn "get" (type-params) (params) (named-type "T")
        (block (return (member (ident "self") "item"))))))
    (class "Point" "Obj" (type-params) (fields) (methods))
    (fn @4:1-9:9 "main" (type-params) (params (param "args" (array-type (named-type "Str")) (qual view)))
      (named-type "int")
      (block
        (decl (var "x" (optional-type (named-type "int")) (none)))
        (decl (var "t" (tuple-type (named-type "int") (named-type "m::T")) (tuple (int 1) (int -2))))
        (decl (var "g" (generic-type "Box" (named-type "float")) (ident "b")))
        (assign (ident "y") (float 1.5))
        (expr (call "f" (type-args (named-type "bool")) (float inf) (float -inf) (float nan) (float 2e3)))
        (if (bool true) (block (break)) (if (bool false) (block (continue)) (block)))
        (while (unary not (bool false)) (block))
        (member-assign (ident "p") "x" (char 97))
        (subscript-assign (ident "a") (int 0) (string "q\"\\\n\t\r\x41"))
        (match (ident "v")
          (type-arm "b" (named-type "Point") (block))
          (value-arm "" (int 3) (block))
          (wildcard-arm "" (block)))
        (destructure (targets (target @5:1-5:2 "a" _) (target "" (named-type "int"))) (ident "t"))
        (expr (method-call (ident "s") "len"))
        (expr (ternary (ident "c") (array) (array (int 1))))
        (expr (subscript (ident "a") (binary add (int 1) (int 2))))
        (expr (enum-value "Color" "Red"))
        (expr (tuple-index (ident "t") 1))
        (expr (array-repeat (array (int 1) (int 2)) 3))
        (return _)))))
)";
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *tu = read(text, ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  EXPECT_EQ(tu->getImports().size(), 2u);
  EXPECT_EQ(tu->getEnumDecls().size(), 1u);
  EXPECT_EQ(tu->getGenericClassDecls().size(), 1u);
  EXPECT_EQ(tu->getClassDecls().size(), 1u);
  ASSERT_EQ(tu->getFuncDecls().size(), 1u);
  EXPECT_TRUE(tu->getImports()[1]->isSystem());
  EXPECT_EQ(*tu->getImports()[0]->getModules()[1].Alias, "alias");
  // Builtins and bootstrap classes are the canonical types; other names are
  // stubs for Sema, a qualified one always.
  auto *main = tu->getFuncDecls()[0];
  EXPECT_EQ(main->getReturnType(), ctx.getIntTy());
  auto *argTy = ast::cast<ast::ArrayType>(main->getParams()[0].ParamType);
  EXPECT_EQ(argTy->getElementType(), ctx.getStrTy());
  EXPECT_EQ(main->getParams()[0].Mode, ast::ParamMode::View);
  auto &stmts = main->getBody()->getStatements();
  auto *tdecl =
      ast::cast<ast::VarDecl>(ast::cast<ast::DeclStmt>(stmts[1])->getDecl());
  auto *tt = ast::cast<ast::TupleType>(tdecl->getType());
  EXPECT_NE(tt->getElementType(1), ctx.lookupType("T"));
  EXPECT_EQ(ast::cast<ast::ClassType>(tt->getElementType(1))->getName(),
            "m::T");
  auto *sa = ast::cast<ast::SubscriptAssignStmt>(stmts[8]);
  EXPECT_EQ(ast::cast<ast::StringLiteral>(sa->getValue())->getValue(),
            "q\"\\\n\t\rA");
  auto *ds = ast::cast<ast::DestructureStmt>(stmts[10]);
  EXPECT_EQ(ds->getTargets()[0].Loc.getLineStart(), 5u);
  EXPECT_TRUE(ds->getTargets()[1].isSkip());
  auto *rep = ast::cast<ast::ArrayLiteralExpr>(
      ast::cast<ast::ExprStmt>(stmts[stmts.size() - 2])->getExpr());
  EXPECT_TRUE(rep->isRepeat());
  EXPECT_EQ(rep->getRepeatCount(), 3);
  EXPECT_EQ(
      ast::cast<ast::ArrayLiteralExpr>(rep->getElements()[0])->getLength(), 2);
  // And it writes back to the same AST.
  std::string again = write(*tu);
  ast::ASTContext ctx2;
  ast::TranslationUnit *tu2 = read(again, ctx2, error);
  ASSERT_NE(tu2, nullptr) << error << "\n" << again;
  EXPECT_EQ(write(*tu2), again);
  EXPECT_EQ(dump(tu2), dump(tu));
}

// Floats read back exactly as written (the writer's %.17g), subnormals and
// the extremes included.
TEST(ASTInterchange, ReadsFloatsExactly) {
  for (double v : {0.1, -2.5, 0.0, -0.0, 5e-324, 2.2250738585072014e-308,
                   1.7976931348623157e308, -1.7976931348623157e308}) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.17g", v);
    std::string text = std::string("(paykan-ast 1 (unit (fn \"f\" "
                                   "(type-params) (params) _ (block "
                                   "(expr (float ") +
                       buf + "))))))";
    ast::ASTContext ctx;
    std::string error;
    ast::TranslationUnit *tu = read(text, ctx, error);
    ASSERT_NE(tu, nullptr) << buf << ": " << error;
    auto &stmts = tu->getFuncDecls()[0]->getBody()->getStatements();
    auto *lit = ast::cast<ast::FloatLiteral>(
        ast::cast<ast::ExprStmt>(stmts[0])->getExpr());
    double got = lit->getValue();
    EXPECT_EQ(got, v) << buf;
    EXPECT_EQ(std::signbit(got), std::signbit(v)) << buf;
  }
}

// Every malformed input is an error with its position.
TEST(ASTInterchange, RejectsMalformedInput) {
  struct Case {
    const char *Text;
    const char *Error;
  };
  const Case cases[] = {
      {"", "1:1: the text is empty: expected (paykan-ast ...)"},
      {"x", "1:1: expected (paykan-ast ...)"},
      {"(paykan-ast 1 (unit)) x", "1:23: unexpected text after the "
                                  "(paykan-ast ...) form"},
      {"( paykan-ast)", "1:1: expected (paykan-ast <version> (unit ...))"},
      {"(\"x\")", "1:2: expected a tag after '('"},
      {"(1)", "1:3: expected a tag after '(', not '1'"},
      {"(paykan-ast 1 (unit)", "1:21: unterminated list (paykan-ast ...) "
                               "from 1:1"},
      {"(other 1 (unit))", "1:1: expected (paykan-ast <version> (unit ...)), "
                           "not (other ...)"},
      {"(paykan-ast 2 (unit))", "1:13: unsupported AST format version 2 "
                                "(this paykan reads version 1)"},
      {"(paykan-ast 99999999999999999999 (unit))",
       "1:13: unsupported AST format version 99999999999999999999 (this "
       "paykan reads version 1)"},
      {"(paykan-ast 1 (block))", "1:15: expected (unit ...)"},
      {"(paykan-ast 1 (unit \"x\"))",
       "1:21: expected a declaration: (import ...), (enum ...), (class ...), "
       "(struct ...), (fn ...), (trait ...) or (impl ...)"},
      {"(paykan-ast 1 (unit (var \"x\" _ _)))",
       "1:21: (var ...) is not a top-level declaration (import, enum, class, "
       "struct, fn, trait, impl)"},
      {"(paykan-ast 1 (unit (import false \"\")))",
       "1:21: (import ...) names no module"},
      {"(paykan-ast 1 (unit (import maybe \"\")))",
       "1:29: expected true or false: whether the import is a system import "
       "(::name)"},
      {"(paykan-ast 1 (unit (import false \"\" (mod \"m\"))))",
       "1:38: expected (module \"name\" \"alias\")"},
      {"(paykan-ast 1 (unit (enum \"\")))",
       "1:27: empty name: the enum's name"},
      {"(paykan-ast 1 (unit (enum)))",
       "1:21: (enum ...) is missing the enum's name"},
      {"(paykan-ast 1 (unit (enum @1:1 \"E\")))",
       "1:27: malformed location '@1:1' (expected "
       "@line:column-line:column)"},
      {"(paykan-ast 1 (unit (class \"C\" \"\" (type-params) (fields (int 1)) "
       "(methods))))",
       "1:57: expected a field: (var ...)"},
      {"(paykan-ast 1 (unit (class \"C\" \"\" (type-params) (fields (var \"f\" "
       "_ _)) (methods))))",
       "1:57: a field has a type and no initialiser"},
      {"(paykan-ast 1 (unit (class \"C\" \"\" (type-params) (fields) "
       "(methods (var \"x\" _ _)))))",
       "1:67: expected a method: (fn ...)"},
      {"(paykan-ast 1 (unit (class \"C\" \"\" (type-params) (fields) "
       "(methods) 1)))",
       "1:68: unexpected field in (class ...)"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params (p)) _ "
       "(block))))",
       "1:51: expected (param \"name\" TYPE)"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (if))))",
       "1:54: expected (block ...): the function's body"},
      {"(paykan-ast 1 (unit (fn \"f\" (tparams) (params) _ (block))))",
       "1:29: expected (type-params ...)"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) x (block))))",
       "1:52: expected a list: the return type or _"},
      // Types.
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) (int) "
       "(block))))",
       "1:52: (int ...) is not a type (named-type, array-type, "
       "fixed-array-type, optional-type, tuple-type, fn-type, generic-type, "
       "fallible-type)"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) (optional-type "
       "(named-type \"void\")) (block))))",
       "1:52: optional type 'void?' is not supported"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) (optional-type "
       "(optional-type (named-type \"int\"))) (block))))",
       "1:52: nested optional type 'int?"
       "?' is not supported"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) (tuple-type "
       "(named-type \"int\")) (block))))",
       "1:52: a tuple type needs at least two element types"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) (generic-type "
       "\"Box\") (block))))",
       "1:52: a generic type needs a type argument"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) (array-type) "
       "(block))))",
       "1:52: (array-type ...) is missing the element type"},
      // Statements and expressions.
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(jump)))))",
       "1:61: (jump ...) is not a statement"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(if (bool true) (block) (while (bool true) (block)))))))",
       "1:85: the else branch is a (block ...) or an (if ...)"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(destructure (targets (target \"a\" _)) (ident \"t\"))))))",
       "1:74: a destructuring needs at least two targets"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(destructure (targets (t)) (ident \"t\"))))))",
       "1:83: expected (target \"name\" TYPE-or-_)"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(match (ident \"x\") (arm \"\" (block)))))))",
       "1:80: (arm ...) is not a match arm (type-arm, value-arm, "
       "wildcard-arm)"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(match (ident \"x\") 1)))))",
       "1:80: expected a match arm"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(assign (var \"x\" _ _) (int 1))))))",
       "1:69: expected (ident ...)"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (frob))))))",
       "1:67: (frob ...) is not an expression"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (unary minus (int 1)))))))",
       "1:74: unknown unary operator 'minus' (neg, not, bitnot, move, "
       "await)"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (binary plus (int 1) (int 2)))))))",
       "1:75: unknown binary operator 'plus'"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (binary \"add\" (int 1) (int 2)))))))",
       "1:75: expected a symbol: the operator"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (char 256))))))",
       "1:67: a char is a byte value, 0 to 255"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (float 1.5x))))))",
       "1:74: not a floating-point number: 1.5x"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (float 1e999))))))",
       "1:74: not a floating-point number: 1e999"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (float -1e999))))))",
       "1:74: not a floating-point number: -1e999"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (float 1e-400))))))",
       "1:74: not a floating-point number: 1e-400"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (float 0x1p3))))))",
       "1:74: not a floating-point number: 0x1p3"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (float 1.5e))))))",
       "1:74: not a floating-point number: 1.5e"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (int \"1\"))))))",
       "1:72: expected an integer: the value"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (array-repeat (int 0) 0))))))",
       "1:67: an array has at least one element"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (array-repeat (int 0) -3))))))",
       "1:67: an array has at least one element"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (array-repeat (int 0)))))))",
       "1:67: (array-repeat ...) is missing the count"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (array-repeat (int 0) n))))))",
       "1:89: expected an integer: the count"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (array-repeat))))))",
       "1:67: (array-repeat ...) is missing the repeated value"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (tuple (int 1)))))))",
       "1:67: a tuple needs at least two elements"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (tuple-index (ident \"t\") -1))))))",
       "1:67: a tuple index is not negative"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (call \"f\" (type-args 1)))))))",
       "1:88: expected a type"},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
       "(expr (ident \"x\" \"y\"))))))",
       "1:78: unexpected field in (ident ...)"},
      // Strings.
      {"(paykan-ast 1 (unit (enum \"E\" \"a\\q\")))",
       "1:34: unknown escape \\q in a string"},
      {"(paykan-ast 1 (unit (enum \"E\" \"a\\x4\")))",
       "1:34: \\x needs two hexadecimal digits"},
      {"(paykan-ast 1 (unit (enum \"E\" \"a\nb\")))",
       "1:33: a newline in a string (write it as \\n)"},
      {"(paykan-ast 1 (unit (enum \"E\" \"ab", "1:34: unterminated string"},
  };
  for (const Case &c : cases) {
    ast::ASTContext ctx;
    std::string error;
    EXPECT_EQ(read(c.Text, ctx, error), nullptr) << c.Text;
    EXPECT_EQ(error, c.Error) << c.Text;
  }
}

TEST(ASTInterchange, NestingIsBounded) {
  // (paykan-ast 1 (unit (fn ... (block (expr <unary> (int 1)))))): every
  // unary is a level of nesting, as the function's body is.
  auto nested = [](unsigned unary) {
    std::string text = "(paykan-ast 1 (unit (fn \"f\" (type-params) (params) "
                       "_ (block (expr ";
    for (unsigned i = 0; i < unary; ++i)
      text += "(unary neg ";
    text += "(int 1)";
    text += std::string(unary, ')') + ")))))";
    return text;
  };
  ast::ASTContext ctx;
  std::string error;
  // The text is at most kMaxDepth lists deep...
  EXPECT_EQ(read(nested(ic::kMaxDepth), ctx, error), nullptr);
  EXPECT_NE(error.find("nesting too deep (more than 4112 levels)"),
            std::string::npos)
      << error;
  // ... and the AST the frontends' 512 levels.
  EXPECT_NE(read(nested(511), ctx, error), nullptr) << error;
  EXPECT_EQ(read(nested(512), ctx, error), nullptr);
  EXPECT_NE(error.find("nesting too deep (more than 512 levels)"),
            std::string::npos)
      << error;
}

namespace {

/// The program @p source parsed by the recursive-descent frontend: its
/// driver, which holds the AST, or null after a syntax error.
std::unique_ptr<parser::ParserDriver> parseSource(const std::string &source) {
  static int counter = 0;
  auto path = std::filesystem::temp_directory_path() /
              ("paykan_interchange_" + std::to_string(::getpid()) + "_" +
               std::to_string(counter++) + ".pkn");
  std::ofstream(path) << source;
  auto driver = std::make_unique<parser::ParserDriver>("recursive-descent");
  std::ostringstream quiet;
  sema::DiagEngine diag(quiet);
  driver->setDiagEngine(&diag);
  const int rc = driver->parseFile(path.string());
  std::filesystem::remove(path);
  return rc == 0 ? std::move(driver) : nullptr;
}

std::string repeat(const std::string &s, int n) {
  std::string out;
  for (int i = 0; i < n; ++i)
    out += s;
  return out;
}

/// `n` nested @p open ... @p close around @p inner.
std::string nest(const std::string &open, const std::string &inner,
                 const std::string &close, int n) {
  return repeat(open, n) + inner + repeat(close, n);
}

std::string mainOf(const std::string &body) {
  return "fn main() -> int { " + body + " return 0; }\n";
}

std::string mainAst(const std::string &stmt) {
  return "(paykan-ast 1 (unit (fn \"main\" (type-params) (params) "
         "(named-type \"int\") (block " +
         stmt + " (return (int 0))))))";
}

const std::string kInt = "(named-type \"int\")";

} // namespace

// The reader holds the AST to the frontends' nesting limit and counts the
// levels the recursive-descent frontend counts (docs/grammar.md section 9):
// each construct parsed at the limit reads back, and the AST one level
// deeper is rejected with the frontends' message.  `n` levels inside the
// function's body, as GrammarEdgeTests counts them.
TEST(ASTInterchange, NestingLimitIsTheFrontends) {
  struct Kind {
    const char *What;
    std::string (*Source)(int);
    std::string (*Ast)(int);
  };
  const Kind kinds[] = {
      {"blocks", [](int n) { return mainOf(nest("{ ", "", "} ", n)); },
       [](int n) { return mainAst(nest("(block ", "", ")", n)); }},
      {"prefix operators",
       [](int n) { return mainOf("x = " + repeat("-", n) + "a;"); },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(unary neg ", "(ident \"a\")", ")", n) + ")");
       }},
      {"calls",
       [](int n) { return mainOf("x = " + nest("f(", "1", ")", n) + ";"); },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(call \"f\" (type-args) ", "(int 1)", ")", n) +
                        ")");
       }},
      {"subscripts",
       [](int n) { return mainOf("x = " + nest("a[", "1", "]", n) + ";"); },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(subscript (ident \"a\") ", "(int 1)", ")", n) +
                        ")");
       }},
      {"lambda bodies",
       [](int n) { return mainOf("f = " + repeat("fn() => ", n) + "0;"); },
       [](int n) {
         return mainAst("(assign (ident \"f\") " +
                        nest("(lambda (params) _ (block (return ", "(int 0)",
                             ")) (inferred))", n) +
                        ")");
       }},
      {"expression bodies",
       [](int n) {
         return "fn f() => " + repeat("-", n) + "1;\n" + mainOf("");
       },
       [](int n) {
         return "(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ "
                "(block (return " +
                nest("(unary neg ", "(int 1)", ")", n) + ")) (inferred))))";
       }},
      {"function-type results",
       [](int n) { return mainOf("x: " + repeat("() -> ", n) + "int = f;"); },
       [](int n) {
         return mainAst("(decl (var \"x\" " +
                        nest("(fn-type (params) ", kInt, ")", n) +
                        " (ident \"f\")))");
       }},
      {"lambda result types",
       [](int n) {
         return mainOf("f = fn() -> " + repeat("() -> ", n - 1) + "int => g;");
       },
       [](int n) {
         return mainAst("(assign (ident \"f\") (lambda (params) " +
                        nest("(fn-type (params) ", kInt, ")", n - 1) +
                        " (block (return (ident \"g\")))))");
       }},
      {"slice types",
       [](int n) {
         return mainOf("x: " + repeat("[", n) + "int" + repeat("]", n) +
                       " = y;");
       },
       [](int n) {
         return mainAst("(decl (var \"x\" " +
                        nest("(array-type ", kInt, ")", n) +
                        " (ident \"y\")))");
       }},
      {"fixed-size array types",
       [](int n) {
         return mainOf("x: " + repeat("[", n) + "int" + repeat("; 1]", n) +
                       " = y;");
       },
       [](int n) {
         return mainAst("(decl (var \"x\" " +
                        nest("(fixed-array-type ", kInt, " 1)", n) +
                        " (ident \"y\")))");
       }},
      {"arrays of a type application",
       [](int n) {
         return mainOf("x: " + repeat("[", n - 1) + "B<int>" +
                       repeat("]", n - 1) + " = y;");
       },
       [](int n) {
         return mainAst("(decl (var \"x\" " +
                        nest("(array-type ",
                             "(generic-type \"B\" " + kInt + ")", ")", n - 1) +
                        " (ident \"y\")))");
       }},
      {"elif chains",
       [](int n) { return mainOf("if a { }" + repeat(" elif a { }", n - 1)); },
       [](int n) {
         return mainAst(nest("(if (ident \"a\") (block) ", "_", ")", n));
       }},
      // An operand the grammar writes in parentheses is the level its
      // parenthesis is, in the AST, which has none.
      {"right operands",
       [](int n) {
         return mainOf("x = " + nest("a + (", "a + a", ")", n) + ";");
       },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(binary add (ident \"a\") ",
                             "(binary add (ident \"a\") (ident \"a\"))", ")",
                             n) +
                        ")");
       }},
      {"right operands of and",
       [](int n) {
         return mainOf("x = " + nest("a and (", "a and a", ")", n) + ";");
       },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(binary and (ident \"a\") ",
                             "(binary and (ident \"a\") (ident \"a\"))", ")",
                             n) +
                        ")");
       }},
      {"comparisons of comparisons",
       [](int n) {
         return mainOf("x = " + nest("(", "a == b", ") == b", n) + ";");
       },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(binary eq ",
                             "(binary eq (ident \"a\") (ident \"b\"))",
                             " (ident \"b\"))", n) +
                        ")");
       }},
      // Shifts do not chain either (docs/grammar.md section 7).
      {"shifts of shifts",
       [](int n) {
         return mainOf("x = " + nest("(", "a << b", ") << b", n) + ";");
       },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(binary shl ",
                             "(binary shl (ident \"a\") (ident \"b\"))",
                             " (ident \"b\"))", n) +
                        ")");
       }},
      // Error results (docs/language/20-errors.md): `try` is a prefix
      // operator; a result is a level over its success and its members.
      {"try prefixes",
       [](int n) { return mainOf("x = " + repeat("try ", n) + "a;"); },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(try ", "(ident \"a\")", ")", n) + ")");
       }},
      {"error set members",
       [](int n) {
         return mainOf("x: int ! " + nest("B<", "int", ">", n - 1) + " = y;");
       },
       [](int n) {
         return mainAst("(decl (var \"x\" (fallible-type " + kInt + " " +
                        nest("(generic-type \"B\" ", kInt, ")", n - 1) +
                        ") (ident \"y\")))");
       }},
      {"results of type applications",
       [](int n) {
         return mainOf("x: " + nest("B<", "int", ">", n - 1) + " ! A = y;");
       },
       [](int n) {
         return mainAst("(decl (var \"x\" (fallible-type " +
                        nest("(generic-type \"B\" ", kInt, ")", n - 1) +
                        " (named-type \"A\")) (ident \"y\")))");
       }},
      {"complements",
       [](int n) { return mainOf("x = " + repeat("~", n) + "a;"); },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(unary bitnot ", "(ident \"a\")", ")", n) + ")");
       }},
      // `-(a + ...)`: the prefix operator and the parenthesis, two levels.
      {"operations under a prefix operator",
       [](int n) {
         return mainOf("x = " + std::string(n % 2 ? "-" : "") +
                       nest("-(a + ", "a", ")", n / 2) + ";");
       },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        std::string(n % 2 ? "(unary neg " : "") +
                        nest("(unary neg (binary add (ident \"a\") ",
                             "(ident \"a\")", "))", n / 2) +
                        (n % 2 ? ")" : "") + ")");
       }},
      {"operations a suffix applies to",
       [](int n) {
         return mainOf("x = " + nest("(a + ", "a", ").m()", n) + ";");
       },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(method-call (binary add (ident \"a\") ",
                             "(ident \"a\")", ") \"m\")", n) +
                        ")");
       }},
      // `if (if a then 1 else 2) then 1 else 2`: the conditional and the
      // parenthesis, two levels; an even count is in a block.
      {"conditionals as conditions",
       [](int n) {
         const int k = (n + 1 - n % 2) / 2;
         const std::string x =
             "x = " +
             nest("if (", "if a then 1 else 2", ") then 1 else 2", k - 1) + ";";
         return mainOf(n % 2 ? x : "{ " + x + " }");
       },
       [](int n) {
         const int k = (n + 1 - n % 2) / 2;
         const std::string x =
             "(assign (ident \"x\") " +
             nest("(ternary ", "(ternary (ident \"a\") (int 1) (int 2))",
                  " (int 1) (int 2))", k - 1) +
             ")";
         return mainAst(n % 2 ? x : "(block " + x + ")");
       }},
  };
  for (const Kind &k : kinds) {
    auto parsed = parseSource(k.Source(511));
    ASSERT_NE(parsed, nullptr) << k.What;
    EXPECT_EQ(parseSource(k.Source(512)), nullptr) << k.What;
    ast::ASTContext ctx;
    std::string error;
    EXPECT_NE(read(write(*parsed->getRoot()), ctx, error), nullptr)
        << k.What << ": " << error;
    EXPECT_NE(read(k.Ast(511), ctx, error), nullptr) << k.What << ": " << error;
    EXPECT_EQ(read(k.Ast(512), ctx, error), nullptr) << k.What;
    EXPECT_NE(error.find("nesting too deep (more than 512 levels)"),
              std::string::npos)
        << k.What << ": " << error;
  }
}

// Error results (docs/language/20-errors.md): every new form, written and
// read back, is the same AST; `--emit-ast` writes the documented tags.
TEST(Interchange, ErrorResultsRoundTrip) {
  parser::ParserDriver driver("recursive-descent");
  auto path = std::filesystem::temp_directory_path() /
              ("paykan_interchange_err_" + std::to_string(::getpid()) + ".pkn");
  {
    std::ofstream(path)
        << "class NotFound;\n"
           "fn f(a: int? ! A, b: (int ! A)?, c: (int ! A) ! B, "
           "d: (int) -> int ! A, e: ((int) -> int) ! A, g: shared view C ! A, "
           "h: (int ! A, Str)) -> ! NotFound | io::Denied | Wrap<int> {\n"
           "  x = try a.m() + 1;\n"
           "  y = try await t;\n"
           "  if x > 0 { raise NotFound(); }\n"
           "  k = fn(z: int) => raise NotFound();\n"
           "  l = Box<! A>(f<int ! E>(1));\n"
           "  match g() { v: int { } e: _ { raise e; } }\n"
           "  return;\n"
           "}\n";
  }
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  std::string text = write(*driver.getRoot());
  for (const char *tag :
       {"(fallible-type", "(raise", "(try", "(wildcard-arm @8:26-8:43 \"e\""})
    EXPECT_NE(text.find(tag), std::string::npos) << tag << "\n" << text;
  // `! E`'s success is `void`; a nested result's is a result.
  EXPECT_NE(text.find("(fallible-type @2:140-2:175\n"
                      "        (named-type \"void\")"),
            std::string::npos)
      << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), dump(driver.getRoot()));
  EXPECT_EQ(write(*back), text);
}

// The reader makes the checks the grammar makes of the new forms.
TEST(Interchange, ErrorResultChecks) {
  struct Case {
    const char *Type;
    const char *Error;
  };
  const std::string pre = "(paykan-ast 1 (unit (fn \"f\" (type-params) "
                          "(params (param \"x\" ";
  for (const Case &c : {
           Case{"(fallible-type (named-type \"int\"))",
                "an error set needs at least one error type"},
           Case{"(fallible-type)", "(fallible-type ...) is missing the "
                                   "success type"},
           Case{"(fallible-type (named-type \"int\") (named-type \"void\"))",
                "an error set's member is the name of an error type, not "
                "'void'"},
           Case{"(fallible-type (named-type \"int\") (tuple-type (named-type "
                "\"A\") (named-type \"B\")))",
                "an error set's member is the name of an error type "
                "(named-type, generic-type), not (tuple-type ...)"},
           Case{"(fallible-type (named-type \"int\") (fallible-type "
                "(named-type \"int\") (named-type \"A\")))",
                "an error set's member is the name of an error type "
                "(named-type, generic-type), not (fallible-type ...)"},
           Case{"(fallible-type (named-type \"int\") (qualified-type "
                "\"shared\" (named-type \"A\")))",
                "an error set's member is the name of an error type "
                "(named-type, generic-type), not (qualified-type ...)"},
           Case{"(fallible-type (named-type \"int\") (fn-type (params) "
                "(named-type \"int\")))",
                "an error set's member is the name of an error type "
                "(named-type, generic-type), not (fn-type ...)"},
           Case{"(fallible-type (qualified-type \"shared\") (named-type "
                "\"A\"))",
                "a result's success type is a type, not a qualifier alone"},
           Case{"(qualified-type \"mutex\" (fallible-type (named-type "
                "\"C\") (named-type \"A\")))",
                "a qualifier covers a result's success type, not the result: "
                "\"mutex\" qualifies a fallible type"},
           Case{"(atomic-type (fallible-type (named-type \"int\") "
                "(named-type \"A\")))",
                "'atomic' covers a result's success type, not the result"},
       }) {
    ast::ASTContext ctx;
    std::string error;
    EXPECT_EQ(read(pre + c.Type + ")) _ (block))))", ctx, error), nullptr)
        << c.Type;
    EXPECT_NE(error.find(c.Error), std::string::npos)
        << c.Type << ": " << error;
  }
  // A nested result and an optional one read.
  for (const char *good :
       {"(fallible-type (fallible-type (named-type \"int\") (named-type "
        "\"A\")) (named-type \"B\"))",
        "(optional-type (fallible-type (named-type \"int\") (named-type "
        "\"A\")))",
        "(fallible-type (named-type \"void\") (generic-type \"W\" (named-type "
        "\"int\")) (named-type \"m::E\"))"}) {
    ast::ASTContext ctx;
    std::string error;
    EXPECT_NE(read(pre + good + ")) _ (block))))", ctx, error), nullptr)
        << good << ": " << error;
  }
  ast::ASTContext ctx;
  std::string error;
  EXPECT_EQ(read("(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ "
                 "(block (raise)))))",
                 ctx, error),
            nullptr);
  EXPECT_NE(error.find("(raise ...) is missing the raised error"),
            std::string::npos)
      << error;
  EXPECT_EQ(read("(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ "
                 "(block (expr (try))))))",
                 ctx, error),
            nullptr);
  EXPECT_NE(error.find("(try ...) is missing the operand"), std::string::npos)
      << error;
  // An inferred lambda's body is one `return` of a value, or one `raise`
  // (`fn() => raise E()`, which Sema reports).
  EXPECT_NE(read("(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ "
                 "(block (expr (lambda (params) _ (block (raise (ident "
                 "\"e\"))) (inferred)))))))",
                 ctx, error),
            nullptr)
      << error;
}

// The reader holds the AST to the frontends' chain limit too, counting the
// links the recursive-descent frontend counts: each chain parsed at the
// limit, 2048 links, reads back, and the AST one link longer is rejected
// with the frontends' message.
TEST(ASTInterchange, ChainLimitIsTheFrontends) {
  struct Kind {
    const char *What;
    std::string (*Source)(int);
    std::string (*Ast)(int);
  };
  const Kind kinds[] = {
      {"+ chains",
       [](int n) { return mainOf("x = a" + repeat(" + 1", n) + ";"); },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(binary add ", "(ident \"a\")", " (int 1))", n) +
                        ")");
       }},
      {"& chains",
       [](int n) { return mainOf("x = a" + repeat(" & 1", n) + ";"); },
       [](int n) {
         return mainAst(
             "(assign (ident \"x\") " +
             nest("(binary bitand ", "(ident \"a\")", " (int 1))", n) + ")");
       }},
      {"method calls",
       [](int n) { return mainOf("x = a" + repeat(".m()", n) + ";"); },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(method-call ", "(ident \"a\")", " \"m\")", n) +
                        ")");
       }},
      {"fields", [](int n) { return mainOf("x = a" + repeat(".f", n) + ";"); },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(member ", "(ident \"a\")", " \"f\")", n) + ")");
       }},
      {"tuple indexes",
       [](int n) { return mainOf("x = a" + repeat(".0", n) + ";"); },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(tuple-index ", "(ident \"a\")", " 0)", n) + ")");
       }},
      {"subscripts",
       [](int n) { return mainOf("x = a" + repeat("[1]", n) + ";"); },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(subscript ", "(ident \"a\")", " (int 1))", n) +
                        ")");
       }},
      {"calls of function values",
       [](int n) { return mainOf("x = (a)" + repeat("()", n) + ";"); },
       [](int n) {
         return mainAst("(assign (ident \"x\") " +
                        nest("(call-value ", "(ident \"a\")", ")", n) + ")");
       }},
      {"fields assigned to",
       [](int n) { return mainOf("a" + repeat(".f", n) + " = 1;"); },
       [](int n) {
         return mainAst("(member-assign " +
                        nest("(member ", "(ident \"a\")", " \"f\")", n - 1) +
                        " \"f\" (int 1))");
       }},
      {"elements assigned to",
       [](int n) { return mainOf("a" + repeat("[1]", n) + " = 1;"); },
       [](int n) {
         return mainAst(
             "(subscript-assign " +
             nest("(subscript ", "(ident \"a\")", " (int 1))", n - 1) +
             " (int 1) (int 1))");
       }},
  };
  for (const Kind &k : kinds) {
    auto parsed = parseSource(k.Source(2048));
    ASSERT_NE(parsed, nullptr) << k.What;
    EXPECT_EQ(parseSource(k.Source(2049)), nullptr) << k.What;
    ast::ASTContext ctx;
    std::string error;
    EXPECT_NE(read(write(*parsed->getRoot()), ctx, error), nullptr)
        << k.What << ": " << error;
    EXPECT_NE(read(k.Ast(2048), ctx, error), nullptr)
        << k.What << ": " << error;
    EXPECT_EQ(read(k.Ast(2049), ctx, error), nullptr) << k.What;
    EXPECT_NE(error.find("nesting too deep (more than 2048 levels)"),
              std::string::npos)
        << k.What << ": " << error;
  }
}

// The deepest AST within the frontends' limits, a chain of 2048 links in
// 511 levels of lambdas declared in blocks (four lists a level), is written
// and read back: kMaxDepth holds it.
TEST(ASTInterchange, TheDeepestProgramRoundTrips) {
  auto parsed =
      parseSource(mainOf(repeat("let f = fn() { ", 511) + "x = a" +
                         repeat(" + 1", 2048) + ";" + repeat(" };", 511)));
  ASSERT_NE(parsed, nullptr);
  const std::string text = write(*parsed->getRoot());
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(write(*back), text);
}

// A `view fn` ends with `(qual view)`; nothing else qualifies a function.
TEST(ASTInterchange, ViewFn) {
  parser::ParserDriver driver("recursive-descent");
  auto path =
      std::filesystem::temp_directory_path() /
      ("paykan_interchange_view_" + std::to_string(::getpid()) + ".pkn");
  {
    std::ofstream(path) << "class C { n: int;\n"
                           "  view fn get() -> int { return self.n; }\n"
                           "  fn set() { self.n = 1; } }\n";
  }
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  std::string text = write(*driver.getRoot());
  EXPECT_EQ(text.find("(qual view)"), text.rfind("(qual view)")) << text;
  EXPECT_NE(text.find("(qual view)"), std::string::npos) << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  const auto &methods = back->getClassDecls()[0]->getMethods();
  EXPECT_TRUE(methods[0]->isView());
  EXPECT_FALSE(methods[1]->isView());
  EXPECT_EQ(dump(back), dump(driver.getRoot()));
  EXPECT_EQ(write(*back), text);

  for (const char *bad : {"(qual edit)", "(qual)", "(qual frob)"}) {
    std::string doc = "(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ "
                      "(block) " +
                      std::string(bad) + ")))";
    EXPECT_EQ(read(doc, ctx, error), nullptr) << bad;
    EXPECT_NE(error.find("expected (qual view)"), std::string::npos)
        << bad << ": " << error;
  }
}

// A borrowed result is a `(qual view)` / `(qual edit)` after the return
// type, which it needs.
TEST(ASTInterchange, BorrowedResults) {
  const std::string text =
      "(paykan-ast 1 (unit (fn \"f\" (type-params) (params (param \"a\" "
      "(named-type \"Str\") (qual view))) (named-type \"Str\") (qual view) "
      "(block))))";
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *tu = read(text, ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  EXPECT_EQ(tu->getFuncDecls()[0]->getResultMode(), ast::ParamMode::View);
  std::string written = write(*tu);
  // The parameter's and the result's.
  EXPECT_NE(written.find("(qual view)"), written.rfind("(qual view)"))
      << written;
  ast::ASTContext ctx2;
  ast::TranslationUnit *back = read(written, ctx2, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), dump(tu));

  const std::string bad = "(paykan-ast 1 (unit (fn \"f\" (type-params) "
                          "(params) _ (qual view) (block))))";
  EXPECT_EQ(read(bad, ctx, error), nullptr);
  EXPECT_NE(error.find("a borrowed result needs a type"), std::string::npos)
      << error;
}

// A parameter's mode is the optional `(qual view)` / `(qual edit)` item.
TEST(ASTInterchange, ParamModes) {
  parser::ParserDriver driver("recursive-descent");
  auto path =
      std::filesystem::temp_directory_path() /
      ("paykan_interchange_modes_" + std::to_string(::getpid()) + ".pkn");
  {
    std::ofstream(path) << "fn bump(n: edit int, by: view int, k: int) { }\n"
                           "class C;\n"
                           "impl C { fn __init__(n: view int) { } }\n";
  }
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  std::string text = write(*driver.getRoot());
  std::string flat; // one line: every run of whitespace is one space
  for (char c : text)
    if (!std::isspace(static_cast<unsigned char>(c)))
      flat += c;
    else if (!flat.empty() && flat.back() != ' ')
      flat += ' ';
  for (const char *param :
       {"(param @1:9-1:20 \"n\" (named-type \"int\") (qual edit))",
        "(param @1:22-1:34 \"by\" (named-type \"int\") (qual view))",
        "(param @1:36-1:42 \"k\" (named-type \"int\"))"})
    EXPECT_NE(flat.find(param), std::string::npos) << param << "\n" << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), dump(driver.getRoot()));
  EXPECT_EQ(write(*back), text);

  for (const char *bad : {"(qual)", "(qual frob)", "(qual view edit)",
                          "(qual \"view\")", "(qual let)"}) {
    std::string doc = "(paykan-ast 1 (unit (fn \"f\" (type-params) (params "
                      "(param \"n\" (named-type \"int\") " +
                      std::string(bad) + ")) _ (block))))";
    EXPECT_EQ(read(doc, ctx, error), nullptr) << bad;
    EXPECT_NE(error.find("expected (qual view) or (qual edit)"),
              std::string::npos)
        << bad << ": " << error;
  }
}

// A borrowed element's mode follows its type, `(qual view)` as a
// parameter's does: in an array type, a fixed-size one (before its length)
// and a tuple type, each element its own.
TEST(ASTInterchange, BorrowedElements) {
  parser::ParserDriver driver("recursive-descent");
  auto path =
      std::filesystem::temp_directory_path() /
      ("paykan_interchange_elements_" + std::to_string(::getpid()) + ".pkn");
  {
    std::ofstream(path)
        << "fn f(a: [view Str; 2], b: view [view Str], c: (view Str, edit "
           "int, int), d: [(view Str, int); 2], e: [view [Str; 2]; 3]) { }\n";
  }
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  std::string text = write(*driver.getRoot());
  std::string flat; // one line: every run of whitespace is one space
  for (char c : text)
    if (!std::isspace(static_cast<unsigned char>(c)))
      flat += c;
    else if (!flat.empty() && flat.back() != ' ')
      flat += ' ';
  for (const char *part :
       {"(fixed-array-type @1:9-1:22 (named-type \"Str\") (qual view) 2)",
        "(array-type @1:32-1:42 (named-type \"Str\") (qual view)) (qual view)",
        "(tuple-type @1:47-1:72 (named-type \"Str\") (qual view) (named-type "
        "\"int\") (qual edit) (named-type \"int\"))",
        "(tuple-type @1:78-1:93 (named-type \"Str\") (qual view) (named-type "
        "\"int\")) 2)",
        "(fixed-array-type @1:108-1:116 (named-type \"Str\") 2) (qual view) "
        "3)"})
    EXPECT_NE(flat.find(part), std::string::npos) << part << "\n" << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), dump(driver.getRoot()));
  EXPECT_EQ(write(*back), text);

  for (const char *bad :
       {"(fixed-array-type (named-type \"Str\") (qual frob) 2)",
        "(array-type (named-type \"Str\") (qual let))",
        "(tuple-type (named-type \"Str\") (qual) (named-type \"int\"))"}) {
    std::string doc = "(paykan-ast 1 (unit (fn \"f\" (type-params) (params "
                      "(param \"n\" " +
                      std::string(bad) + ")) _ (block))))";
    EXPECT_EQ(read(doc, ctx, error), nullptr) << bad;
    EXPECT_NE(error.find("expected (qual view) or (qual edit)"),
              std::string::npos)
        << bad << ": " << error;
  }
}

// A parameter is written with its location, `n: int` (the caret of an
// error about it); read without one, which is optional, it is at its
// function's or its lambda's.
TEST(ASTInterchange, ParamLocations) {
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *tu =
      read("(paykan-ast 1 (unit (fn @2:1-4:2 \"f\" (type-params) (params "
           "(param @2:6-2:12 \"a\" (named-type \"int\")) (param \"b\" "
           "(named-type \"int\"))) _ (block (expr (lambda @3:7-3:20 (params "
           "(param \"x\" (named-type \"int\"))) _ (block)))))))",
           ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  auto *f = tu->getFuncDecls()[0];
  const ast::SourceLocation a = f->getParams()[0].Loc;
  EXPECT_EQ(a.getLineStart(), 2u);
  EXPECT_EQ(a.getColumnStart(), 6u);
  EXPECT_EQ(a.getColumnEnd(), 12u);
  const ast::SourceLocation b = f->getParams()[1].Loc;
  EXPECT_EQ(b.getLineStart(), 2u);
  EXPECT_EQ(b.getColumnStart(), 1u);
  EXPECT_EQ(b.getLineEnd(), 4u);
  auto *lambda = ast::cast<ast::LambdaExpr>(
      ast::cast<ast::ExprStmt>(f->getBody()->getStatements()[0])->getExpr());
  const ast::SourceLocation x = lambda->getParams()[0].Loc;
  EXPECT_EQ(x.getLineStart(), 3u);
  EXPECT_EQ(x.getColumnStart(), 7u);
  // Written back with the locations it was given.
  std::string text = write(*tu);
  EXPECT_NE(text.find("(param @2:6-2:12 \"a\""), std::string::npos) << text;
  EXPECT_NE(text.find("(param @2:1-4:2 \"b\""), std::string::npos) << text;
  EXPECT_NE(text.find("(param @3:7-3:20 \"x\""), std::string::npos) << text;
}

// A `let` local is a `var` with a trailing `(let)`.
// `[T; n]` is `(fixed-array-type TYPE INT)`, with a length of at least 1 or
// `_`, inferred.
TEST(ASTInterchange, FixedArrayTypes) {
  const std::string text =
      "(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block (decl "
      "(var \"a\" (fixed-array-type (fixed-array-type (named-type \"int\") "
      "3) 2) (array-repeat (array-repeat (int 0) 3) 2))) (decl (var \"b\" "
      "(fixed-array-type (named-type \"int\") _) (array (int 1))))))))";
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *tu = read(text, ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  std::string d = dump(tu);
  EXPECT_NE(d.find("FixedArrayType 2\n"), std::string::npos) << d;
  EXPECT_NE(d.find("FixedArrayType 3\n"), std::string::npos) << d;
  EXPECT_NE(d.find("FixedArrayType _\n"), std::string::npos) << d;
  std::string written = write(*tu);
  EXPECT_NE(written.find("(fixed-array-type\n"), std::string::npos) << written;
  EXPECT_NE(written.find(" _)"), std::string::npos) << written;
  ast::ASTContext ctx2;
  ast::TranslationUnit *back = read(written, ctx2, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), d);

  struct Case {
    const char *Type;
    const char *Error;
  };
  for (const Case &c :
       {Case{"(fixed-array-type (named-type \"int\") 0)",
             "a fixed-size array has at least one element"},
        Case{"(fixed-array-type (named-type \"int\"))", "the length"},
        Case{"(fixed-array-type (named-type \"int\") n)",
             "expected an integer or _: the length"},
        Case{"(fixed-array-type 3)", "the element type"}}) {
    std::string doc = "(paykan-ast 1 (unit (fn \"f\" (type-params) (params "
                      "(param \"a\" " +
                      std::string(c.Type) + ")) _ (block))))";
    EXPECT_EQ(read(doc, ctx, error), nullptr) << c.Type;
    EXPECT_NE(error.find(c.Error), std::string::npos)
        << c.Type << ": " << error;
  }
}

// `[v; n]` is `(array-repeat EXPR INT)`, the value and its count (at least
// 1), and reads back as the same literal.
TEST(ASTInterchange, RepeatArrayLiterals) {
  parser::ParserDriver driver("recursive-descent");
  auto path =
      std::filesystem::temp_directory_path() /
      ("paykan_interchange_repeat_" + std::to_string(::getpid()) + ".pkn");
  {
    std::ofstream(path) << "fn main() -> int {\n"
                           "  xs = [0; 3];\n"
                           "  x = 1;\n"
                           "  g = [[x + 1; 2]; 16384];\n"
                           "  return 0;\n"
                           "}\n";
  }
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  std::string text = write(*driver.getRoot());
  std::string flat; // one line: every run of whitespace is one space
  for (char c : text)
    if (!std::isspace(static_cast<unsigned char>(c)))
      flat += c;
    else if (!flat.empty() && flat.back() != ' ')
      flat += ' ';
  for (const char *e :
       {"(array-repeat @2:8-2:14 (int @2:9-2:10 0) 3)",
        "(array-repeat @4:7-4:26 (array-repeat @4:8-4:18 (binary @4:9-4:14 add "
        "(ident @4:9-4:10 \"x\") (int @4:13-4:14 1)) 2) 16384)"})
    EXPECT_NE(flat.find(e), std::string::npos) << e << "\n" << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  std::string d = dump(back);
  EXPECT_EQ(d, dump(driver.getRoot()));
  EXPECT_NE(d.find("ArrayLiteralExpr <2:8-2:14> 3 copies\n"), std::string::npos)
      << d;
  EXPECT_NE(d.find("16384 copies\n"), std::string::npos) << d;
  EXPECT_EQ(write(*back), text);
  // A list of one element stays a list.
  std::string one = "(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ "
                    "(block (expr (array (int 7)))))))";
  ast::TranslationUnit *list = read(one, ctx, error);
  ASSERT_NE(list, nullptr) << error;
  EXPECT_NE(dump(list).find("ArrayLiteralExpr 1 elements\n"), std::string::npos)
      << dump(list);
}

// A `weak` local or class field is a `var` with a trailing `(weak)`.
TEST(ASTInterchange, WeakDeclarations) {
  const std::string text =
      "(paykan-ast 1 (unit "
      "(class \"Node\" \"\" (type-params) (fields (var \"parent\" "
      "(optional-type (named-type \"Node\")) _ (weak))) (methods)) "
      "(fn \"f\" (type-params) (params) _ (block "
      "(decl (var \"w\" (optional-type (named-type \"Node\")) (ident \"x\") "
      "(weak))) (decl (var \"u\" _ (ident \"x\") (weak))) "
      "(decl (var \"e\" (optional-type (named-type \"Node\")) _ (weak)))))))";
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *tu = read(text, ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  std::string d = dump(tu);
  EXPECT_NE(d.find("VarDecl 'parent' weak type\n"), std::string::npos) << d;
  EXPECT_NE(d.find("VarDecl 'w' weak type\n"), std::string::npos) << d;
  EXPECT_NE(d.find("VarDecl 'u' weak\n"), std::string::npos) << d;
  EXPECT_NE(d.find("VarDecl 'e' weak type\n"), std::string::npos) << d;
  std::string written = write(*tu);
  EXPECT_NE(written.find("(weak)"), std::string::npos) << written;
  ast::ASTContext ctx2;
  ast::TranslationUnit *back = read(written, ctx2, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), d);

  struct Case {
    const char *Var;
    const char *Error;
  };
  for (const Case &c :
       {Case{"(var \"n\" _ (ident \"x\") (weak x))", "(weak) takes no fields"},
        Case{"(var \"n\" _ (ident \"x\") (let) (weak))",
             "a weak declaration is neither let nor a borrow"},
        Case{"(var \"n\" _ (ident \"x\") (qual view) (weak))",
             "a weak declaration is neither let nor a borrow"},
        Case{"(var \"n\" _ _ (weak))",
             "a weak declaration has a type or an initialiser"}}) {
    std::string doc = "(paykan-ast 1 (unit (fn \"f\" (type-params) (params) "
                      "_ (block (decl " +
                      std::string(c.Var) + ")))))";
    EXPECT_EQ(read(doc, ctx, error), nullptr) << c.Var;
    EXPECT_NE(error.find(c.Error), std::string::npos) << c.Var << ": " << error;
  }
  // A destructuring target that declares one has the same trailing
  // (weak), its type written or not.
  const std::string targets =
      "(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
      "(destructure (targets (target \"w\" (qualified-type \"shared\" "
      "(optional-type (named-type \"Node\"))) (weak)) (target \"v\" _ "
      "(weak)) (target \"k\" _)) (ident \"t\"))))))";
  tu = read(targets, ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  d = dump(tu);
  EXPECT_NE(d.find("targets={w: weak type, v: weak type, k}"),
            std::string::npos)
      << d;
  written = write(*tu);
  EXPECT_NE(written.find("(target \"v\" _\n              (weak))"),
            std::string::npos)
      << written;
  ast::ASTContext ctx3;
  back = read(written, ctx3, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), d);
  EXPECT_EQ(read("(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ "
                 "(block (destructure (targets (target \"w\" _ (weak x)) "
                 "(target \"k\" _)) (ident \"t\"))))))",
                 ctx, error),
            nullptr);
  EXPECT_NE(error.find("(weak) takes no fields"), std::string::npos) << error;
  std::string field = "(paykan-ast 1 (unit (struct \"S\" (type-params) "
                      "(fields (var \"p\" (optional-type (named-type \"P\")) "
                      "_ (weak))))))";
  EXPECT_EQ(read(field, ctx, error), nullptr);
  EXPECT_NE(error.find("a struct field cannot be weak"), std::string::npos)
      << error;
}

TEST(ASTInterchange, LetLocals) {
  const std::string text = "(paykan-ast 1 (unit (fn \"f\" (type-params) "
                           "(params) _ (block (decl (var \"n\" _ (int 1) "
                           "(let))) (decl (var \"m\" (named-type \"int\") "
                           "(int 2)))))))";
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *tu = read(text, ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  std::string d = dump(tu);
  EXPECT_NE(d.find("VarDecl 'n' let\n"), std::string::npos) << d;
  EXPECT_NE(d.find("VarDecl 'm' type\n"), std::string::npos) << d;
  std::string written = write(*tu);
  EXPECT_NE(
      written.find("(var \"n\" _\n            (int 1)\n            (let)))"),
      std::string::npos)
      << written;
  ast::ASTContext ctx2;
  ast::TranslationUnit *back = read(written, ctx2, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), d);

  struct Case {
    const char *Var;
    const char *Error;
  };
  for (const Case &c :
       {Case{"(var \"n\" _ (int 1) (let x))", "(let) takes no fields"},
        Case{"(var \"n\" (named-type \"int\") _ (let))",
             "a let declaration has an initialiser"},
        Case{"(var \"n\" _ (int 1) (let) (let))",
             "unexpected field in (var ...)"}}) {
    std::string doc = "(paykan-ast 1 (unit (fn \"f\" (type-params) (params) "
                      "_ (block (decl " +
                      std::string(c.Var) + ")))))";
    EXPECT_EQ(read(doc, ctx, error), nullptr) << c.Var;
    EXPECT_NE(error.find(c.Error), std::string::npos) << c.Var << ": " << error;
  }
  std::string field = "(paykan-ast 1 (unit (class \"C\" \"\" (type-params) "
                      "(fields (var \"n\" (named-type \"int\") _ (let))) "
                      "(methods))))";
  EXPECT_EQ(read(field, ctx, error), nullptr);
  EXPECT_NE(error.find("a let declaration has an initialiser"),
            std::string::npos)
      << error;
}

// A local declaration has an initialiser, as the grammar's has (`x: int;` is
// not a statement), but a `weak` one, which starts as None.  It was read
// without one, and a `Str` local was a null reference at run time.  A for
// loop's variable and a field have none, outside a `decl`.
TEST(ASTInterchange, ALocalDeclarationHasAnInitialiser) {
  ast::ASTContext ctx;
  std::string error;
  EXPECT_EQ(read("(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ "
                 "(block (decl (var \"s\" (named-type \"Str\") _))))))",
                 ctx, error),
            nullptr);
  EXPECT_EQ(error, "1:67: a local declaration has an initialiser (only a "
                   "(weak) one may leave it out)");
  ast::TranslationUnit *tu =
      read("(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
           "(decl (var \"w\" (optional-type (named-type \"Obj\")) _ (weak))) "
           "(for (var \"i\" _ _) (int 0) (int 3) _ (block))))))",
           ctx, error);
  EXPECT_NE(tu, nullptr) << error;
}

// A value arm's pattern is a literal, as the grammar's is: one of a
// negative number (`(int -1)`, `(float -2.5)`) included, but not an
// expression, which failed PIR verification (`switch case %1 is not a
// constant`) after Sema took it.
TEST(ASTInterchange, AValueArmsPatternIsALiteral) {
  const std::string pre = "(paykan-ast 1 (unit (fn \"f\" (type-params) "
                          "(params) _ (block (match (ident \"x\") (value-arm "
                          "\"\" ";
  for (const char *pattern :
       {"(ident \"k\")", "(binary add (int 1) (int 2))", "(unary neg (int 1))",
        "(call \"g\" (type-args))"}) {
    ast::ASTContext ctx;
    std::string error;
    EXPECT_EQ(read(pre + pattern + " (block)))))))", ctx, error), nullptr)
        << pattern;
    EXPECT_EQ(error, "1:94: a value arm's pattern is a literal (int, float, "
                     "bool, char, string or none)")
        << pattern;
  }
  for (const char *pattern :
       {"(int -1)", "(int -9223372036854775808)", "(float -2.5)", "(bool true)",
        "(char 97)", "(string \"s\")", "(none)"}) {
    ast::ASTContext ctx;
    std::string error;
    EXPECT_NE(read(pre + pattern + " (block)))))))", ctx, error), nullptr)
        << pattern << ": " << error;
  }
}

// An enum has a variant and a match an arm, as the grammar's have: an enum
// without one was read and checked, and a match without one ran.
TEST(ASTInterchange, AnEnumHasAVariantAndAMatchAnArm) {
  ast::ASTContext ctx;
  std::string error;
  EXPECT_EQ(read("(paykan-ast 1 (unit (enum \"E\") (fn \"f\" (type-params) "
                 "(params) _ (block))))",
                 ctx, error),
            nullptr);
  EXPECT_EQ(error, "1:21: an enum needs at least one variant");
  EXPECT_EQ(read("(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ "
                 "(block (match (ident \"x\"))))))",
                 ctx, error),
            nullptr);
  EXPECT_EQ(error, "1:61: a match needs at least one arm");
}

// Only a type arm and a wildcard arm bind the subject: the binding of a
// value arm is "".  A wildcard arm's, `e: _ { }`, binds what the arms above
// leave (docs/language/20-errors.md).
TEST(ASTInterchange, OnlyATypeArmAndAWildcardArmHaveABinding) {
  const std::string pre = "(paykan-ast 1 (unit (fn \"f\" (type-params) "
                          "(params) _ (block (match (ident \"x\") ";
  {
    ast::ASTContext ctx;
    std::string error;
    EXPECT_EQ(read(pre + "(value-arm \"b\" (int 1) (block)))))))", ctx, error),
              nullptr);
    EXPECT_EQ(error,
              "1:91: (value-arm ...) has no binding: its binding is \"\"");
  }
  {
    ast::ASTContext ctx;
    std::string error;
    auto *tu = read(pre + "(wildcard-arm \"w\" (block)))))))", ctx, error);
    ASSERT_NE(tu, nullptr) << error;
    auto *m = ast::cast<ast::MatchStmt>(
        tu->getFuncDecls()[0]->getBody()->getStatements()[0]);
    EXPECT_TRUE(m->getArms()[0]->isWildcard());
    EXPECT_EQ(m->getArms()[0]->getBinding(), "w");
  }
  ast::ASTContext ctx;
  std::string error;
  EXPECT_NE(read(pre + "(type-arm \"b\" (named-type \"Str\") (block)) " +
                     "(value-arm \"\" (int 1) (block)) " +
                     "(wildcard-arm \"\" (block)))))))",
                 ctx, error),
            nullptr)
      << error;
}

TEST(ASTInterchange, AWildcardArmsBindingTakesAMode) {
  const std::string pre = "(paykan-ast 1 (unit (fn \"f\" (type-params) "
                          "(params) _ (block (match (ident \"x\") ";
  for (const char *mode : {"view", "edit"}) {
    ast::ASTContext ctx;
    std::string error;
    auto *tu =
        read(pre + "(wildcard-arm \"w\" (qual " + mode + ") (block)))))))", ctx,
             error);
    ASSERT_NE(tu, nullptr) << error;
    auto *m = ast::cast<ast::MatchStmt>(
        tu->getFuncDecls()[0]->getBody()->getStatements()[0]);
    EXPECT_TRUE(m->getArms()[0]->isWildcard());
    EXPECT_EQ(ast::paramModeName(m->getArms()[0]->getMode()),
              std::string(mode));
    // And back out again.
    const std::string text = write(*tu);
    EXPECT_NE(text.find("(wildcard-arm \"w\"\n            (qual " +
                        std::string(mode) + ")"),
              std::string::npos)
        << text;
  }
  {
    // `_ { }` binds nothing, so it says nothing about how.
    ast::ASTContext ctx;
    std::string error;
    EXPECT_EQ(
        read(pre + "(wildcard-arm \"\" (qual view) (block)))))))", ctx, error),
        nullptr);
    EXPECT_EQ(error, "1:80: an arm without a binding has no mode");
  }
  {
    ast::ASTContext ctx;
    std::string error;
    EXPECT_EQ(read(pre + "(wildcard-arm \"w\" (qual shared) (block)))))))", ctx,
                   error),
              nullptr);
    EXPECT_EQ(error, "1:98: expected (qual view) or (qual edit)");
  }
}

// A NAME is what the grammar writes where it stands (docs/grammar.md
// sections 1 and 5): an identifier, not a keyword; a qualified name only
// for a callee, a type, an enum, a superclass, an `impl`'s type and an
// import's base; `typeof(x)` only as an untyped parameter's type; and a
// tuple index only as an assigned field.  `a b`, `io::x` and `../..` were
// read, and a plugin could name what no program can (`$::m::_f`).  The
// compiler's own templates (a `.pkm`'s TMPL section) keep their canonical
// names.
TEST(ASTInterchange, NamesAreTheGrammars) {
  const std::string fn = "(paykan-ast 1 (unit (fn \"f\" (type-params) "
                         "(params) _ (block ";
  struct Case {
    std::string Text;
    const char *Error;
  };
  const Case cases[] = {
      {fn + "(decl (var \"a b\" _ (int 1)))))))",
       "expected an identifier: the variable's name, not \"a b\""},
      {fn + "(decl (var \"match\" _ (int 1)))))))",
       "expected an identifier: the variable's name, not \"match\""},
      {fn + "(decl (var \"_\" _ (int 1)))))))",
       "expected an identifier: the variable's name, not \"_\""},
      {fn + "(decl (var \"1x\" _ (int 1)))))))",
       "expected an identifier: the variable's name, not \"1x\""},
      // Quoted as the format writes it, not with the raw bytes.
      {fn + "(decl (var \"K\\x00z\\n\\\"\" _ (int 1)))))))",
       "expected an identifier: the variable's name, not \"K\\x00z\\n\\\"\""},
      {fn + "(assign (ident \"io::x\") (int 3))))))",
       "expected an identifier: the name, not \"io::x\""},
      {fn + "(destructure (targets (target \"io::a\" _) (target \"b\" _)) "
            "(ident \"t\"))))))",
       "expected an identifier: the target's name (\"\" for _), not "
       "\"io::a\""},
      {fn + "(expr (call \"$rt.panic\" (type-args)))))))",
       "expected an identifier or a qualified name (a::b): the callee's "
       "name, not \"$rt.panic\""},
      {fn + "(expr (call \"$::m::_f\" (type-args)))))))",
       "expected an identifier or a qualified name (a::b): the callee's "
       "name, not \"$::m::_f\""},
      {fn + "(expr (call \"m::\" (type-args)))))))",
       "expected an identifier or a qualified name (a::b): the callee's "
       "name, not \"m::\""},
      {fn + "(member-assign (ident \"t\") \"01\" (int 1))))))",
       "expected an identifier or a tuple index: the field's name, not "
       "\"01\""},
      {fn + "(expr (member (ident \"t\") \"0\"))))))",
       "expected an identifier: the field's name, not \"0\""},
      {fn + "(decl (var \"x\" (named-type \"[int; 3]\") (int 1)))))))",
       "expected an identifier, a qualified name (a::b) or an untyped "
       "parameter's typeof(x): the type's name, not \"[int; 3]\""},
      {"(paykan-ast 1 (unit (fn \"foo::bar\" (type-params) (params) _ "
       "(block))))",
       "expected an identifier: the function's name, not \"foo::bar\""},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params \"T U\") (params) _ "
       "(block))))",
       "expected an identifier or an untyped parameter's typeof(x): a type "
       "parameter, not \"T U\""},
      {"(paykan-ast 1 (unit (import true \"\" (module \"io\" \"a::b\"))))",
       "expected an identifier: the alias, not \"a::b\""},
      {"(paykan-ast 1 (unit (import false \"../..\" (module \"m\" \"\"))))",
       "expected an identifier or a qualified name (a::b): the base path, "
       "not \"../..\""},
      {"(paykan-ast 1 (unit (import true \"\" (module \"../etc\" \"\"))))",
       "expected an identifier: the module's name, not \"../etc\""},
      {"(paykan-ast 1 (unit (class \"C\" \"a b\" (type-params) (fields) "
       "(methods))))",
       "expected an identifier or a qualified name (a::b): the superclass, "
       "not \"a b\""},
      {"(paykan-ast 1 (unit (enum \"E\" \"A\" \"B-C\")))",
       "expected an identifier: a variant, not \"B-C\""},
  };
  for (const Case &c : cases) {
    ast::ASTContext ctx;
    std::string error;
    EXPECT_EQ(read(c.Text, ctx, error), nullptr) << c.Text;
    EXPECT_NE(error.find(c.Error), std::string::npos)
        << c.Text << ": " << error;
  }
  // What the grammar writes there reads.
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *tu = read(
      "(paykan-ast 1 (unit (import false \"a::b\" (module \"m\" \"x\")) "
      "(class \"C\" \"m::Base\" (type-params) (fields) (methods)) "
      "(impl \"geo::Point\" (methods)) "
      "(fn \"g\" (type-params \"typeof(x)\") "
      "(params (param \"x\" (named-type \"typeof(x)\"))) _ (block)) "
      "(fn \"f\" (type-params) (params) _ (block "
      "(decl (var \"_t\" (named-type \"m::T\") (call \"m::f\" (type-args)))) "
      "(member-assign (ident \"t\") \"0\" (int 1)) "
      "(member-assign (ident \"t\") \"x9\" (int 1)) "
      "(expr (enum-value \"m::E\" \"A\"))))))",
      ctx, error);
  EXPECT_NE(tu, nullptr) << error;
  // A template's canonical names are the compiler's own.
  const std::string tmpl = "(paykan-ast " + kVersion +
                           " (unit (fn \"f\" (type-params \"T\") (params) _ "
                           "(block (expr (call \"$::m::_f\" (type-args)))))))";
  ic::ReadError err;
  EXPECT_NE(ic::read(tmpl, ctx, err, ic::Origin::Templates), nullptr)
      << err.str();
  EXPECT_EQ(ic::read(tmpl, ctx, err), nullptr);
}

// A `for` loop is its variable as a `var` with no initialiser, the range's
// ends, the step or `_`, the body, and a trailing `(inclusive)` for `..=`.
TEST(ASTInterchange, ForLoops) {
  const std::string text =
      "(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
      "(for (var \"i\" _ _) (int 0) (int 3) _ (block)) "
      "(for (var \"b\" (named-type \"u8\") _) (int 9) (int 0) "
      "(unary neg (int 3)) (block) (inclusive))))))";
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *tu = read(text, ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  std::string d = dump(tu);
  EXPECT_NE(d.find("ForStmt ..\n"), std::string::npos) << d;
  EXPECT_NE(d.find("ForStmt ..= step\n"), std::string::npos) << d;
  EXPECT_NE(d.find("VarDecl 'b' type\n"), std::string::npos) << d;
  std::string written = write(*tu);
  EXPECT_NE(written.find("(inclusive)"), std::string::npos) << written;
  ast::ASTContext ctx2;
  ast::TranslationUnit *back = read(written, ctx2, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), d);

  struct Case {
    const char *For;
    const char *Error;
  };
  for (const Case &c :
       {Case{"(for (var \"i\" _ (int 1)) (int 0) (int 3) _ (block))",
             "a for loop's variable is a name and a type or _ only"},
        Case{"(for (var \"i\" _ _) (int 0) (int 3) _ (block) (inclusive x))",
             "(inclusive) takes no fields"},
        Case{"(for (var \"i\" _ _) (int 0) _ (block))", "the end of the range"},
        Case{"(for (var \"i\" _ _) (int 0) (int 3) _)", "the loop's body"}}) {
    std::string doc = "(paykan-ast 1 (unit (fn \"f\" (type-params) (params) "
                      "_ (block " +
                      std::string(c.For) + "))))";
    EXPECT_EQ(read(doc, ctx, error), nullptr) << c.For;
    EXPECT_NE(error.find(c.Error), std::string::npos) << c.For << ": " << error;
  }
}

// A variant with fields is `(variant "Name" (var "f" TYPE _)...)` among the
// enum's bare variant names.
TEST(ASTInterchange, EnumVariantsWithFields) {
  const std::string text =
      "(paykan-ast 1 (unit (enum \"E\" \"A\" (variant \"B\" "
      "(var \"x\" (named-type \"int\") _) (var \"s\" (named-type \"Str\") _)) "
      "\"C\")))";
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *tu = read(text, ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  std::string d = dump(tu);
  EXPECT_NE(d.find("EnumDecl 'E' {A, B(x, s), C}"), std::string::npos) << d;
  std::string written = write(*tu);
  EXPECT_NE(written.find("(variant \"B\""), std::string::npos) << written;
  ast::ASTContext ctx2;
  ast::TranslationUnit *back = read(written, ctx2, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), d);

  struct Case {
    const char *Variant;
    const char *Error;
  };
  for (const Case &c :
       {Case{"(variant \"B\")", "(variant) needs at least one field"},
        Case{"(variant \"B\" (var \"x\" (named-type \"int\") (int 1)))",
             "a variant's field is a name and a type only"},
        Case{"(variant \"B\" (var \"x\" _ _))",
             "a variant's field is a name and a type only"},
        Case{"(variant \"\" (var \"x\" (named-type \"int\") _))",
             "empty name"}}) {
    std::string doc =
        "(paykan-ast 1 (unit (enum \"E\" " + std::string(c.Variant) + ")))";
    EXPECT_EQ(read(doc, ctx, error), nullptr) << c.Variant;
    EXPECT_NE(error.find(c.Error), std::string::npos)
        << c.Variant << ": " << error;
  }
}

// A generic enum's type parameters follow its name, `(type-params "T")`; an
// enum value's type arguments its names, `(type-args TYPE...)`.
TEST(ASTInterchange, GenericEnums) {
  const std::string text =
      "(paykan-ast 1 (unit (enum \"M\" (type-params \"T\") (variant \"A\" "
      "(var \"x\" (named-type \"T\") _)) \"B\") (fn \"f\" (type-params) "
      "(params) _ (block (expr (enum-value \"M\" \"B\" (type-args "
      "(named-type \"int\"))))))))";
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *tu = read(text, ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  ASSERT_EQ(tu->getGenericEnumDecls().size(), 1u);
  EXPECT_TRUE(tu->getEnumDecls().empty());
  std::string d = dump(tu);
  EXPECT_NE(d.find("EnumDecl 'M' <T> {A(x), B}"), std::string::npos) << d;
  EXPECT_NE(d.find("EnumValueExpr 'M::B' 1 type args"), std::string::npos) << d;
  std::string written = write(*tu);
  EXPECT_NE(written.find("(type-params \"T\")"), std::string::npos) << written;
  ast::ASTContext ctx2;
  ast::TranslationUnit *back = read(written, ctx2, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), d);

  struct Case {
    const char *Doc;
    const char *Error;
  };
  for (const Case &c :
       {Case{"(enum \"M\" (type-params) \"A\")",
             "(type-params) of an enum needs a name"},
        Case{"(fn \"f\" (type-params) (params) _ (block (expr (enum-value "
             "\"M\" \"B\" (type-args)))))",
             "(type-args) of an enum value needs a type"}}) {
    std::string doc = "(paykan-ast 1 (unit " + std::string(c.Doc) + "))";
    EXPECT_EQ(read(doc, ctx, error), nullptr) << c.Doc;
    EXPECT_NE(error.find(c.Error), std::string::npos) << c.Doc << ": " << error;
  }
}

// A local borrow is a `var` with a trailing `(qual view)` or
// `(qual edit)`, and an initialiser.
TEST(ASTInterchange, LocalBorrows) {
  const std::string text =
      "(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
      "(decl (var \"v\" _ (int 1) (qual view))) (decl (var \"i\" "
      "(named-type \"int\") (ident \"v\") (qual edit)))))))";
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *tu = read(text, ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  std::string d = dump(tu);
  EXPECT_NE(d.find("VarDecl 'v' view\n"), std::string::npos) << d;
  EXPECT_NE(d.find("VarDecl 'i' edit type\n"), std::string::npos) << d;
  std::string written = write(*tu);
  ast::ASTContext ctx2;
  ast::TranslationUnit *back = read(written, ctx2, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), d);

  struct Case {
    const char *Var;
    const char *Error;
  };
  for (const Case &c : {Case{"(var \"n\" (named-type \"int\") _ (qual view))",
                             "a local borrow has an initialiser"},
                        Case{"(var \"n\" _ (int 1) (qual view) (let))",
                             "a local borrow cannot be let"},
                        Case{"(var \"n\" _ (int 1) (qual mutable))",
                             "expected (qual view) or (qual edit)"}}) {
    std::string doc = "(paykan-ast 1 (unit (fn \"f\" (type-params) (params) "
                      "_ (block (decl " +
                      std::string(c.Var) + ")))))";
    EXPECT_EQ(read(doc, ctx, error), nullptr) << c.Var;
    EXPECT_NE(error.find(c.Error), std::string::npos) << c.Var << ": " << error;
  }
}

// A `match` arm's mode is a `(qual view)` / `(qual edit)` after its type.
TEST(ASTInterchange, MatchArmModes) {
  const std::string text =
      "(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block "
      "(match (ident \"a\") (type-arm \"d\" (named-type \"Dog\") (qual "
      "view) (block)) (type-arm \"c\" (named-type \"Cat\") (qual edit) "
      "(block)) (wildcard-arm \"\" (block)))))))";
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *tu = read(text, ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  std::string d = dump(tu);
  EXPECT_NE(d.find("MatchArm binding='d' view\n"), std::string::npos) << d;
  EXPECT_NE(d.find("MatchArm binding='c' edit\n"), std::string::npos) << d;
  std::string written = write(*tu);
  ast::ASTContext ctx2;
  ast::TranslationUnit *back = read(written, ctx2, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), d);

  struct Case {
    const char *Arm;
    const char *Error;
  };
  for (const Case &c :
       {Case{"(type-arm \"\" (named-type \"Dog\") (qual view) (block))",
             "an arm without a binding has no mode"},
        Case{"(type-arm \"d\" (named-type \"Dog\") (qual mutable) (block))",
             "expected (qual view) or (qual edit)"}}) {
    std::string doc = "(paykan-ast 1 (unit (fn \"f\" (type-params) (params) "
                      "_ (block (match (ident \"a\") " +
                      std::string(c.Arm) + ")))))";
    EXPECT_EQ(read(doc, ctx, error), nullptr) << c.Arm;
    EXPECT_NE(error.find(c.Error), std::string::npos) << c.Arm << ": " << error;
  }
}

// An error arm (`! e: E { }`) ends with `(error)`; an arm without it, as
// every arm written before the mark, reads unmarked.
TEST(ASTInterchange, ErrorArms) {
  parser::ParserDriver driver("recursive-descent");
  auto path = std::filesystem::temp_directory_path() /
              ("paykan_interchange_arm_" + std::to_string(::getpid()) + ".pkn");
  std::ofstream(path) << "fn f(r: A ! A | B) {\n"
                         "  match r {\n"
                         "    a: view A { }\n"
                         "    ! e: edit A { }\n"
                         "    ! B { }\n"
                         "  }\n"
                         "}\n";
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  std::string text = write(*driver.getRoot());
  EXPECT_NE(text.find("(type-arm @4:5-4:20 \"e\"\n"), std::string::npos)
      << text;
  EXPECT_NE(text.find("(qual edit)\n            (block @4:18-4:18)\n"
                      "            (error))"),
            std::string::npos)
      << text;
  // Only the two marked arms.
  size_t marks = 0;
  for (size_t at = text.find("(error)"); at != std::string::npos;
       at = text.find("(error)", at + 1))
    ++marks;
  EXPECT_EQ(marks, 2u) << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  std::string d = dump(back);
  EXPECT_EQ(d, dump(driver.getRoot()));
  EXPECT_NE(d.find("MatchArm error binding='e' edit\n"), std::string::npos)
      << d;
  EXPECT_NE(d.find("MatchArm binding='a' view\n"), std::string::npos) << d;
  EXPECT_EQ(write(*back), text);

  const std::string pre = "(paykan-ast 1 (unit (fn \"f\" (type-params) "
                          "(params) _ (block (match (ident \"a\") ";
  ast::TranslationUnit *old = read(
      pre + "(type-arm \"e\" (named-type \"A\") (block)))))))", ctx, error);
  ASSERT_NE(old, nullptr) << error;
  EXPECT_NE(dump(old).find("MatchArm binding='e'\n"), std::string::npos);
  struct Case {
    const char *Arm;
    const char *Error;
  };
  for (const Case &c :
       {Case{"(type-arm \"e\" (named-type \"A\") (block) (error x))",
             "(error) takes no fields"},
        Case{"(wildcard-arm \"e\" (block) (error))",
             "unexpected field in (wildcard-arm ...)"},
        Case{"(value-arm \"\" (int 1) (block) (error))",
             "unexpected field in (value-arm ...)"},
        Case{"(type-arm \"e\" (named-type \"A\") (error) (block))",
             "the arm's body"}}) {
    EXPECT_EQ(read(pre + c.Arm + ")))))", ctx, error), nullptr) << c.Arm;
    EXPECT_NE(error.find(c.Error), std::string::npos) << c.Arm << ": " << error;
  }
}

// A template's arm in a `.pkm` ends with how its module writes the arm's
// type, `(spelled "err::Status")`, which the advice of an importer's
// instance spells (MatchArm::getSpelling); a frontend's text never has it.
TEST(ASTInterchange, TemplateArmsKeepTheirModulesSpelling) {
  const std::string text =
      "(paykan-ast 1 (unit (fn \"f\" (type-params \"T\") (params "
      "(param \"r\" (fallible-type (named-type \"T\") "
      "(named-type \"$::error::Status\")))) _ (block (match (ident \"r\") "
      "(type-arm \"e\" (named-type \"$::error::Status\") (block) (error) "
      "(spelled \"err::Status\")) "
      "(type-arm \"v\" (named-type \"T\") (block) (spelled \"T\")))))))";
  const std::string real = replaceAll(text, kSpelled, kReal);
  ast::ASTContext ctx;
  ic::ReadError err;
  ast::TranslationUnit *tu = ic::read(real, ctx, err, ic::Origin::Templates);
  ASSERT_NE(tu, nullptr) << err.str();
  auto *fn = tu->getFuncDecls().empty() ? tu->getGenericFuncDecls().front()
                                        : tu->getFuncDecls().front();
  auto *match =
      ast::cast<ast::MatchStmt>(fn->getBody()->getStatements().front());
  ASSERT_EQ(match->getArms().size(), 2u);
  ASSERT_NE(match->getArms()[0]->getSpelling(), nullptr);
  EXPECT_EQ(*match->getArms()[0]->getSpelling(), "err::Status");
  EXPECT_TRUE(match->getArms()[0]->hasErrorMark());
  ASSERT_NE(match->getArms()[1]->getSpelling(), nullptr);
  EXPECT_EQ(*match->getArms()[1]->getSpelling(), "T");
  // Written back as it was read.
  const std::string back = write(*tu);
  EXPECT_NE(back.find("(error)\n            (spelled \"err::Status\"))"),
            std::string::npos)
      << back;
  EXPECT_NE(back.find("(spelled \"T\"))"), std::string::npos) << back;
  // A frontend writes no spelling.
  std::string error;
  EXPECT_EQ(read("(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ "
                 "(block (match (ident \"a\") (type-arm \"e\" (named-type "
                 "\"A\") (block) (spelled \"A\")))))))",
                 ctx, error),
            nullptr);
  EXPECT_NE(error.find("unexpected field in (type-arm ...)"), std::string::npos)
      << error;
  // One string, nothing else.
  for (const char *bad :
       {"(spelled)", "(spelled \"A\" \"B\")", "(spelled x)"}) {
    std::string t = real;
    t.replace(t.find("(spelled \"T\")"), 13, bad);
    EXPECT_EQ(ic::read(t, ctx, err, ic::Origin::Templates), nullptr) << bad;
  }
}

// A `native fn` (#198) carries (native "symbol") where the body goes.
TEST(Interchange, NativeFunctionRoundTrips) {
  const std::string text = "(paykan-ast 1\n"
                           "  (unit\n"
                           "    (fn \"put\"\n"
                           "      (type-params)\n"
                           "      (params\n"
                           "        (param \"s\"\n"
                           "          (named-type \"Str\")))\n"
                           "      (named-type \"int\")\n"
                           "      (native \"pk_put\"))))\n";
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *tu = read(text, ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  auto *fn = tu->getFuncDecls()[0];
  EXPECT_TRUE(fn->isNative());
  EXPECT_EQ(fn->getNativeSymbol(), "pk_put");
  EXPECT_EQ(fn->getBody(), nullptr);
  EXPECT_EQ(write(*tu), text);

  // A generic one is a template.
  const std::string generic = "(paykan-ast 1\n"
                              "  (unit\n"
                              "    (fn \"pick\"\n"
                              "      (type-params \"T\")\n"
                              "      (params\n"
                              "        (param \"a\"\n"
                              "          (named-type \"T\")\n"
                              "          (qual view)))\n"
                              "      (named-type \"T\")\n"
                              "      (qual view)\n"
                              "      (native \"pk_pick\"))))\n";
  tu = read(generic, ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  ASSERT_EQ(tu->getGenericFuncDecls().size(), 1u);
  EXPECT_TRUE(tu->getGenericFuncDecls()[0]->isNative());
  EXPECT_EQ(write(*tu), generic);
}

// A tree deeper than the format allows is refused, without recursing
// through all of it.
TEST(ASTInterchange, WriteRefusesTooDeepATree) {
  ast::ASTContext ctx;
  ast::Type *ty = ctx.getIntTy();
  for (int i = 0; i < 100000; ++i)
    ty = ctx.make<ast::ArrayType>(ast::SourceLocation(), ty);
  auto *var = ctx.make<ast::VarDecl>(ast::SourceLocation(), ctx.intern("x"), ty,
                                     nullptr);
  auto *body = ctx.make<ast::CompoundStmt>(
      ast::SourceLocation(), std::vector<ast::Stmt *>{ctx.make<ast::DeclStmt>(
                                 ast::SourceLocation(), var)});
  auto *fn = ctx.make<ast::FuncDecl>(ast::SourceLocation(), ctx.intern("f"),
                                     std::vector<ast::Param>{}, nullptr, body);
  auto *tu = ctx.make<ast::TranslationUnit>(
      ast::SourceLocation(), std::vector<ast::ImportDecl *>{},
      std::vector<ast::ClassDecl *>{}, std::vector<ast::FuncDecl *>{fn});
  std::ostringstream os;
  std::string error;
  EXPECT_FALSE(ic::write(*tu, os, error));
  EXPECT_EQ(error, "nesting too deep (more than 4112 levels)");
}

// Only a parsed AST can be written: a type Sema resolves to (an enum type)
// has no interchange form.
TEST(ASTInterchange, WriteRefusesACheckedAST) {
  ast::ASTContext ctx;
  auto *en = ctx.registerEnumType("E", ast::SourceLocation());
  auto *body = ctx.make<ast::CompoundStmt>(ast::SourceLocation());
  auto *fn = ctx.make<ast::FuncDecl>(ast::SourceLocation(), ctx.intern("f"),
                                     std::vector<ast::Param>{}, en, body);
  auto *tu = ctx.make<ast::TranslationUnit>(
      ast::SourceLocation(), std::vector<ast::ImportDecl *>{},
      std::vector<ast::ClassDecl *>{}, std::vector<ast::FuncDecl *>{fn});
  std::ostringstream os;
  std::string error;
  EXPECT_FALSE(ic::write(*tu, os, error));
  EXPECT_EQ(error, "a type no frontend produces (the AST was already checked)");
  auto *nobody =
      ctx.make<ast::FuncDecl>(ast::SourceLocation(), ctx.intern("g"),
                              std::vector<ast::Param>{}, nullptr, nullptr);
  auto *tu2 = ctx.make<ast::TranslationUnit>(
      ast::SourceLocation(), std::vector<ast::ImportDecl *>{},
      std::vector<ast::ClassDecl *>{}, std::vector<ast::FuncDecl *>{nobody});
  EXPECT_FALSE(ic::write(*tu2, os, error));
  EXPECT_EQ(error, "function 'g' has no body");
}

} // namespace

// An `impl` block (#216) is (impl "Type" (methods FN...)); a `static fn`
// ends with (qual static), as a `view fn` ends with (qual view).
// Function types (`fn-type`, with each parameter's mode), lambdas
// (`lambda`) and calls of function values that are not named
// (`call-value`) round-trip (docs/language/14-function-types.md).
TEST(Interchange, FunctionTypesRoundTrip) {
  parser::ParserDriver driver("recursive-descent");
  auto path = std::filesystem::temp_directory_path() /
              ("paykan_interchange_fn_" + std::to_string(::getpid()) + ".pkn");
  {
    std::ofstream(path) << "import ::io; fn apply(f: (view Str, edit int) -> "
                           "bool, g: () -> void) -> "
                           "(int) -> int {\n"
                           "  h = fn(x: int) -> int { return x + 1; };\n"
                           "  log = fn(s: view Str) { io::println(s); };\n"
                           "  k = fn(x: int) => x * 2;\n"
                           "  m = fn(x: int) -> int => x;\n"
                           "  fs: [(int) -> int; 1] = [h];\n"
                           "  n = fs[0](1) + h(2) + apply(f, g)(3);\n"
                           "  return h;\n"
                           "}\n";
  }
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  std::string text = write(*driver.getRoot());
  EXPECT_NE(text.find("(fn-type"), std::string::npos) << text;
  EXPECT_NE(text.find("view"), std::string::npos) << text;
  EXPECT_NE(text.find("(lambda"), std::string::npos) << text;
  EXPECT_NE(text.find("(call-value"), std::string::npos) << text;
  // `fn(x: int) => x * 2` alone is marked: the other one has its type.
  EXPECT_EQ(text.find("(inferred)"), text.rfind("(inferred)")) << text;
  EXPECT_NE(text.find("(inferred)"), std::string::npos) << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), dump(driver.getRoot()));
  EXPECT_EQ(write(*back), text);
}

// (inferred) goes with no result type and a body that is one return of a
// value, as the parser makes for `fn(x: int) => x * 2`.
TEST(Interchange, InferredLambdaResults) {
  ast::ASTContext ctx;
  std::string error;
  for (const char *bad :
       {"(lambda (params) (named-type \"int\") (block (return (int 1))) "
        "(inferred))",
        "(lambda (params) _ (block (return _)) (inferred))",
        "(lambda (params) _ (block (return (int 1)) (return (int 2))) "
        "(inferred))",
        "(lambda (params) _ (block (return (int 1))) (inferred x))"}) {
    std::string doc = "(paykan-ast 1 (unit (fn \"f\" (type-params) (params) "
                      "_ (block (expr " +
                      std::string(bad) + ")))))";
    EXPECT_EQ(read(doc, ctx, error), nullptr) << bad;
    EXPECT_TRUE(error.find("an inferred result needs no result type") !=
                    std::string::npos ||
                error.find("(inferred) takes no fields") != std::string::npos)
        << bad << ": " << error;
  }
}

// A function written `=> expression` with no result type is marked as a
// lambda is: `_` for the result type and a trailing (inferred).
TEST(Interchange, InferredFunctionResults) {
  parser::ParserDriver driver("recursive-descent");
  auto path =
      std::filesystem::temp_directory_path() /
      ("paykan_interchange_inferred_" + std::to_string(::getpid()) + ".pkn");
  std::ofstream(path) << "fn double(x: int) => x * 2;\n"
                         "fn half(x: int) -> int => x / 2;\n"
                         "fn twice<T>(x: T) => x + x;\n";
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  std::string text = write(*driver.getRoot());
  size_t marks = 0;
  for (size_t at = text.find("(inferred)"); at != std::string::npos;
       at = text.find("(inferred)", at + 1))
    ++marks;
  EXPECT_EQ(marks, 2u) << text; // `double` and `twice`, not `half`
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), dump(driver.getRoot()));
  EXPECT_EQ(write(*back), text);

  for (const char *bad :
       {"(fn \"f\" (type-params) (params) (named-type \"int\") "
        "(block (return (int 1))) (inferred))",
        "(fn \"f\" (type-params) (params) _ (block (return _)) (inferred))"}) {
    std::string doc = "(paykan-ast 1 (unit " + std::string(bad) + "))";
    EXPECT_EQ(read(doc, ctx, error), nullptr) << bad;
    EXPECT_NE(error.find("an inferred result needs no result type"),
              std::string::npos)
        << bad << ": " << error;
  }
}

TEST(Interchange, TraitsRoundTrip) {
  parser::ParserDriver driver("recursive-descent");
  auto path =
      std::filesystem::temp_directory_path() /
      ("paykan_interchange_trait_" + std::to_string(::getpid()) + ".pkn");
  {
    std::ofstream(path) << "trait Into<T> { view fn into() -> T; fn f(); }\n"
                           "impl Into<int> for A {\n"
                           "  view fn into() -> int { return 1; }\n"
                           "}\n"
                           "fn show<T is Showable & Into<int>, U>(x: T) {}\n"
                           "class Box<T is Showable> { v: T; }\n";
  }
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  std::string text = write(*driver.getRoot());
  EXPECT_NE(text.find("(trait @1:1-1:47 \"Into\""), std::string::npos) << text;
  EXPECT_NE(text.find("(for"), std::string::npos) << text;
  EXPECT_NE(text.find("(bound \"T\""), std::string::npos) << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  ASSERT_EQ(back->getTraitDecls().size(), 1u);
  EXPECT_EQ(back->getTraitDecls()[0]->getMethods()[0]->getBody(), nullptr);
  EXPECT_EQ(dump(back), dump(driver.getRoot()));
  EXPECT_EQ(write(*back), text);
}

// A parameter named `_` is written and read under that name, with its mode,
// however many a signature has.
TEST(Interchange, UnnamedParametersRoundTrip) {
  parser::ParserDriver driver("recursive-descent");
  auto path =
      std::filesystem::temp_directory_path() /
      ("paykan_interchange_unnamed_" + std::to_string(::getpid()) + ".pkn");
  {
    std::ofstream(path) << "fn f(_: int, _: view Str, b: int) -> int { return "
                           "b; }\n"
                           "fn main() -> int { g = fn(_: int) => 1; return 0; "
                           "}\n";
  }
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  std::string text = write(*driver.getRoot());
  // `_` is no NAME: it is written `""`, as a `for` variable's is.
  EXPECT_NE(text.find("(param @1:6-1:12 \"\"\n"), std::string::npos) << text;
  EXPECT_EQ(text.find("\"_\""), std::string::npos) << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error << "\n" << text;
  const auto &params = back->getFuncDecls()[0]->getParams();
  ASSERT_EQ(params.size(), 3u);
  EXPECT_EQ(params[0].getName(), "_");
  EXPECT_EQ(params[1].getName(), "_");
  EXPECT_EQ(params[1].Mode, ast::ParamMode::View);
  EXPECT_EQ(dump(back), dump(driver.getRoot()));
  EXPECT_EQ(write(*back), text);
}

// A `final class` ends with `(final)`, which takes no fields.
TEST(Interchange, FinalClassesRoundTrip) {
  parser::ParserDriver driver("recursive-descent");
  auto path =
      std::filesystem::temp_directory_path() /
      ("paykan_interchange_final_" + std::to_string(::getpid()) + ".pkn");
  {
    std::ofstream(path) << "final class Leaf { n: int; }\n"
                           "class Open { n: int; }\n"
                           "final class Box<T> { v: T; }\n";
  }
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  std::string text = write(*driver.getRoot());
  EXPECT_NE(text.find("(methods)\n      (final))"), std::string::npos) << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  ASSERT_EQ(back->getClassDecls().size(), 2u);
  EXPECT_TRUE(back->getClassDecls()[0]->isFinal());
  EXPECT_FALSE(back->getClassDecls()[1]->isFinal());
  ASSERT_EQ(back->getGenericClassDecls().size(), 1u);
  EXPECT_TRUE(back->getGenericClassDecls()[0]->isFinal());
  EXPECT_EQ(dump(back), dump(driver.getRoot()));
  EXPECT_EQ(write(*back), text);

  const size_t at = text.find("(final)");
  ASSERT_NE(at, std::string::npos);
  std::string bad = text;
  bad.replace(at, 7, "(final 1)");
  ast::ASTContext ctx2;
  EXPECT_EQ(read(bad, ctx2, error), nullptr);
  EXPECT_NE(error.find("(final) takes no fields"), std::string::npos) << error;
}

TEST(Interchange, ImplBlockRoundTrips) {
  parser::ParserDriver driver("recursive-descent");
  auto path =
      std::filesystem::temp_directory_path() /
      ("paykan_interchange_impl_" + std::to_string(::getpid()) + ".pkn");
  {
    std::ofstream(path) << "class A { n: int; }\n"
                           "impl A {\n"
                           "  view fn read() -> int { return self.n; }\n"
                           "  static fn make() -> A { return A(); }\n"
                           "}\n"
                           "impl Showable for Pair<K, V>;\n"
                           "impl !Sendable for A;\n";
  }
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  std::string text = write(*driver.getRoot());
  EXPECT_NE(text.find("(impl @2:1-5:2 \"A\"\n      (methods"),
            std::string::npos)
      << text;
  // `impl !Sendable for A;` (#378): (not TRAIT) where (for TRAIT) goes.
  EXPECT_NE(text.find("\"A\"\n      (not"), std::string::npos) << text;
  EXPECT_NE(text.find("(qual static)"), std::string::npos) << text;
  EXPECT_NE(text.find("\"Pair\"\n      (type-params \"K\" \"V\")\n      (for"),
            std::string::npos)
      << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  ASSERT_EQ(back->getImplDecls().size(), 3u);
  EXPECT_TRUE(back->getImplDecls()[0]->getMethods()[1]->isStatic());
  EXPECT_EQ(back->getImplDecls()[1]->getTypeParams().size(), 2u);
  EXPECT_FALSE(back->getImplDecls()[1]->isNegative());
  EXPECT_TRUE(back->getImplDecls()[2]->isNegative());
  EXPECT_EQ(dump(back), dump(driver.getRoot()));
  EXPECT_EQ(write(*back), text);
}

// The sized numeric types (docs/design/sized-types.md) are named types in
// the interchange form, written under their printed names (`u64` and `i64`
// are `unsigned` and `int`) and read back to the same builtin types.
TEST(Interchange, SizedTypesRoundTrip) {
  parser::ParserDriver driver("recursive-descent");
  auto path =
      std::filesystem::temp_directory_path() /
      ("paykan_interchange_sized_" + std::to_string(::getpid()) + ".pkn");
  {
    std::ofstream(path)
        << "struct P { r: u8; g: i16; b: u32; a: f32; }\n"
           "fn f(a: u64, b: i64, c: f64, d: f16) -> unsigned {\n"
           "  x: i8 = -1;\n"
           "  y: u16? = 5;\n"
           "  z: [f32; 2] = [0.5, 1.5];\n"
           "  return a + unsigned(b);\n"
           "}\n";
  }
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  std::string text = write(*driver.getRoot());
  for (const char *name :
       {"\"u8\"", "\"i16\"", "\"u32\"", "\"f32\"", "\"unsigned\"", "\"int\"",
        "\"float\"", "\"f16\"", "\"i8\"", "\"u16\""})
    EXPECT_NE(text.find(name), std::string::npos) << name << "\n" << text;
  EXPECT_EQ(text.find("\"u64\""), std::string::npos) << text;
  EXPECT_EQ(text.find("\"i64\""), std::string::npos) << text;
  EXPECT_EQ(text.find("\"f64\""), std::string::npos) << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), dump(driver.getRoot()));
  EXPECT_EQ(write(*back), text);
}

// A module-private initializer, `___init__`, is written as spelled and read
// back as the initializer with its mark.
TEST(Interchange, ModulePrivateInitializerRoundTrips) {
  parser::ParserDriver driver("recursive-descent");
  auto path =
      std::filesystem::temp_directory_path() /
      ("paykan_interchange_init_" + std::to_string(::getpid()) + ".pkn");
  {
    std::ofstream(path) << "class A { n: int; }\n"
                           "impl A {\n"
                           "  fn ___init__(n: int) { self.n = n; }\n"
                           "}\n";
  }
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  const ast::FuncDecl *init =
      driver.getRoot()->getImplDecls()[0]->getMethods()[0];
  EXPECT_EQ(init->getName(), "__init__");
  EXPECT_TRUE(init->isModulePrivateInit());
  std::string text = write(*driver.getRoot());
  EXPECT_NE(text.find("(fn @3:3-3:39 \"___init__\""), std::string::npos)
      << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  const ast::FuncDecl *again = back->getImplDecls()[0]->getMethods()[0];
  EXPECT_EQ(again->getName(), "__init__");
  EXPECT_TRUE(again->isModulePrivateInit());
  EXPECT_EQ(dump(back), dump(driver.getRoot()));
  EXPECT_EQ(write(*back), text);
}

namespace {

/// The unit of a program written to a scratch file and parsed by the
/// recursive-descent frontend.
ast::TranslationUnit *parseProgram(parser::ParserDriver &driver,
                                   const std::string &source,
                                   const std::string &tag) {
  auto path =
      std::filesystem::temp_directory_path() /
      ("paykan_interchange_" + tag + "_" + std::to_string(::getpid()) + ".pkn");
  std::ofstream(path) << source;
  int rc = driver.parseFile(path.string());
  std::filesystem::remove(path);
  return rc == 0 ? driver.getRoot() : nullptr;
}

} // namespace

// A class's pure virtual method (docs/language/05-classes.md) has `_` for
// its body, as a trait method has, and reads back as a method without one.
TEST(Interchange, PureVirtualMethodsRoundTrip) {
  parser::ParserDriver driver("recursive-descent");
  ast::TranslationUnit *tu =
      parseProgram(driver,
                   "class Shape {\n"
                   "  view fn area() -> float;\n"
                   "  fn grow(by: edit float) -> view Shape;\n"
                   "  view fn name() -> Str { return \"shape\"; }\n"
                   "}\n"
                   "class Source<T> { view fn next() -> T; }\n",
                   "pure");
  ASSERT_NE(tu, nullptr);
  std::string text = write(*tu);
  EXPECT_NE(text.find("(fn @2:3-2:27 \"area\"\n          (type-params)\n"
                      "          (params)\n          (named-type \"float\") _\n"
                      "          (qual view))"),
            std::string::npos)
      << text;
  // A borrowed result's `(qual view)` comes before the `_`, a `view fn`'s
  // after it.
  EXPECT_NE(text.find("(named-type @3:35-3:40 \"Shape\")\n          (qual "
                      "view) _)"),
            std::string::npos)
      << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  const auto &methods = back->getClassDecls()[0]->getMethods();
  ASSERT_EQ(methods.size(), 3u);
  EXPECT_EQ(methods[0]->getBody(), nullptr);
  EXPECT_TRUE(methods[0]->isView());
  EXPECT_EQ(methods[1]->getBody(), nullptr);
  EXPECT_EQ(methods[1]->getResultMode(), ast::ParamMode::View);
  EXPECT_NE(methods[2]->getBody(), nullptr);
  EXPECT_EQ(back->getGenericClassDecls()[0]->getMethods()[0]->getBody(),
            nullptr);
  EXPECT_EQ(dump(back), dump(tu));
  EXPECT_EQ(write(*back), text);
}

// Only a class's method (or a trait's) may have `_` for its body: the check
// the recursive-descent frontend makes at the `;`.
TEST(Interchange, OnlyAClassMethodHasNoBody) {
  struct Case {
    const char *Text;
    const char *Error;
  };
  const Case cases[] = {
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ _)))",
       "1:21: function 'f' has `_` for its body: only a class's method can "
       "(a pure virtual method)"},
      {"(paykan-ast 1 (unit (impl \"A\" (methods (fn \"g\" (type-params) "
       "(params) _ _)))))",
       "1:40: function 'g' has `_` for its body: only a class's method can "
       "(a pure virtual method)"},
      {"(paykan-ast 1 (unit (class \"A\" \"\" (type-params) (fields) "
       "(methods (fn \"g\" (type-params) (params) _ (block) (block))))))",
       "1:108: unexpected field in (fn ...)"},
  };
  for (const Case &c : cases) {
    ast::ASTContext ctx;
    std::string error;
    EXPECT_EQ(read(c.Text, ctx, error), nullptr) << c.Text;
    EXPECT_EQ(error, c.Error) << c.Text;
  }
}

// As the parser does, the reader takes only a C identifier that is not a C
// keyword for a native function's C symbol.
TEST(Interchange, NativeSymbolIsACIdentifier) {
  for (const auto &[symbol, why] : {std::pair{"a b", "is not a C identifier"},
                                    std::pair{"9x", "is not a C identifier"},
                                    std::pair{"return", "is a C keyword"}}) {
    ast::ASTContext ctx;
    std::string error;
    std::string text = std::string("(paykan-ast 1 (unit (fn \"f\" "
                                   "(type-params) (params) _ (native \"") +
                       symbol + "\"))))";
    EXPECT_EQ(read(text, ctx, error), nullptr) << symbol;
    EXPECT_NE(error.find(std::string("the C symbol '") + symbol +
                         "' of native function 'f' " + why),
              std::string::npos)
        << symbol << ": " << error;
  }
}

// As in the recursive-descent grammar, only a top-level function is native
// and only an `impl` block's method is a `static fn`: a class body's
// method with either is not read as a pure virtual or a virtual method.
TEST(Interchange, NativeAndStaticOnlyWhereTheGrammarHasThem) {
  struct Case {
    const char *Text;
    const char *Error;
  };
  const char *const kNative = "function 'g' has (native ...) for its body: "
                              "only a top-level function can (a 'native fn')";
  const char *const kStatic = "has (qual static): only an 'impl' block's "
                              "method can (a 'static fn')";
  const Case cases[] = {
      {"(paykan-ast 1 (unit (class \"A\" \"\" (type-params) (fields) "
       "(methods (fn \"g\" (type-params) (params) _ (native \"g\"))))))",
       kNative},
      {"(paykan-ast 1 (unit (impl \"A\" (methods (fn \"g\" (type-params) "
       "(params) _ (native \"g\"))))))",
       kNative},
      {"(paykan-ast 1 (unit (trait \"T\" (type-params) (methods (fn \"g\" "
       "(type-params) (params) _ (native \"g\"))))))",
       kNative},
      {"(paykan-ast 1 (unit (class \"A\" \"\" (type-params) (fields) "
       "(methods (fn \"g\" (type-params) (params) _ _ (qual static))))))",
       kStatic},
      {"(paykan-ast 1 (unit (class \"A\" \"\" (type-params) (fields) "
       "(methods (fn \"g\" (type-params) (params) _ (block) "
       "(qual static))))))",
       kStatic},
      {"(paykan-ast 1 (unit (trait \"T\" (type-params) (methods (fn \"g\" "
       "(type-params) (params) _ _ (qual static))))))",
       kStatic},
      {"(paykan-ast 1 (unit (fn \"f\" (type-params) (params) _ (block) "
       "(qual static))))",
       kStatic},
  };
  for (const Case &c : cases) {
    ast::ASTContext ctx;
    std::string error;
    EXPECT_EQ(read(c.Text, ctx, error), nullptr) << c.Text;
    EXPECT_NE(error.find(c.Error), std::string::npos) << c.Text << "\n"
                                                      << error;
  }
  // Where the grammar has them, they read.
  ast::ASTContext ctx;
  std::string error;
  EXPECT_NE(read("(paykan-ast 1 (unit (impl \"A\" (methods (fn \"make\" "
                 "(type-params) (params) _ (block) (qual static)))) "
                 "(fn \"twice\" (type-params) (params) _ (native "
                 "\"twice\"))))",
                 ctx, error),
            nullptr)
      << error;
}

// A free function, an `impl` block's method and a `static fn` are generic,
// as the grammar has it (#353).  A class body's method (pure virtual or
// not), a constructor, a deinitializer and a method of an `impl ... for`
// block with type parameters of their own get the recursive-descent
// frontend's errors, the constructor's and the deinitializer's wherever a
// type declares them.  A trait's requirement of either name is told it
// cannot be generic, as any requirement, as the frontend tells it (#430).
TEST(Interchange, WhichFunctionsAreGeneric) {
  const std::string requirement("a trait method cannot be generic");
  const std::string method(paykan::frontend::kGenericMethod);
  const std::string init(paykan::frontend::kGenericInit);
  const std::string deinit(paykan::frontend::kGenericDeinit);
  const std::string traitImpl(paykan::frontend::kGenericTraitImplMethod);
  struct Case {
    const char *Text;
    const std::string &Error;
  };
  const Case cases[] = {
      {"(paykan-ast 1 (unit (class \"A\" \"\" (type-params) (fields) "
       "(methods (fn \"f\" (type-params \"T\") (params) _ (block))))))",
       method},
      {"(paykan-ast 1 (unit (class \"A\" \"\" (type-params) (fields) "
       "(methods (fn \"f\" (type-params \"T\") (params) _ _)))))",
       method},
      {"(paykan-ast 1 (unit (impl \"A\" (methods (fn \"__init__\" "
       "(type-params \"T\") (params) _ (block))))))",
       init},
      {"(paykan-ast 1 (unit (impl \"A\" (for (named-type \"Showable\")) "
       "(methods (fn \"toString\" (type-params \"T\") (params) "
       "(named-type \"Str\") (block) (qual view))))))",
       traitImpl},
      {"(paykan-ast 1 (unit (impl \"A\" (methods (fn \"__deinit__\" "
       "(type-params \"T\") (params) _ (block))))))",
       deinit},
      {"(paykan-ast 1 (unit (impl \"A\" (methods (fn \"__deinit__\" "
       "(type-params \"T\") (params) _ (block) (qual static))))))",
       deinit},
      {"(paykan-ast 1 (unit (impl \"A\" (for (named-type \"Showable\")) "
       "(methods (fn \"__deinit__\" (type-params \"T\") (params) _ "
       "(block))))))",
       deinit},
      {"(paykan-ast 1 (unit (class \"A\" \"\" (type-params) (fields) "
       "(methods (fn \"__deinit__\" (type-params \"T\") (params) _ "
       "(block))))))",
       deinit},
      {"(paykan-ast 1 (unit (class \"A\" \"\" (type-params) (fields) "
       "(methods (fn \"__init__\" (type-params \"T\") (params) _ "
       "(block))))))",
       init},
      {"(paykan-ast 1 (unit (trait \"Tr\" (type-params) (methods "
       "(fn \"__init__\" (type-params \"U\") (params (param \"n\" "
       "(named-type \"int\"))) _ _)))))",
       requirement},
      {"(paykan-ast 1 (unit (trait \"Tr\" (type-params) (methods "
       "(fn \"__deinit__\" (type-params \"U\") (params) _ _)))))",
       requirement},
  };
  for (const Case &c : cases) {
    ast::ASTContext ctx;
    std::string error;
    EXPECT_EQ(read(c.Text, ctx, error), nullptr) << c.Text;
    EXPECT_NE(error.find(c.Error), std::string::npos) << c.Text << "\n"
                                                      << error;
  }
  // An `impl` block's method and `static fn` have their own, next to a
  // generic type's; a free function's are its own.
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *tu =
      read("(paykan-ast 1 (unit (class \"Box\" \"\" (type-params \"T\") "
           "(fields (var \"v\" (named-type \"T\") _)) (methods)) "
           "(impl \"Box\" (type-params \"T\") (methods (fn \"get\" "
           "(type-params) (params) (named-type \"T\") (block (return "
           "(member (ident \"self\") \"v\"))) (qual view)) "
           "(fn \"cast\" (type-params (bound \"U\" (named-type "
           "\"Showable\"))) (params (param \"x\" (named-type \"U\"))) "
           "(named-type \"U\") (block (return (ident \"x\"))) (qual view)) "
           "(fn \"id\" (type-params \"V\") (params (param \"y\" "
           "(named-type \"V\"))) (named-type \"V\") (block (return (ident "
           "\"y\"))) (qual static)))) "
           "(fn \"id\" (type-params \"T\") (params (param \"x\" "
           "(named-type \"T\"))) (named-type \"T\") (block (return "
           "(ident \"x\"))))))",
           ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  const auto &methods = tu->getImplDecls()[0]->getMethods();
  ASSERT_EQ(methods.size(), 3u);
  EXPECT_TRUE(methods[0]->getTypeParams().empty());
  ASSERT_EQ(methods[1]->getTypeParams().size(), 1u);
  EXPECT_EQ(*methods[1]->getTypeParams()[0], "U");
  ASSERT_EQ(methods[2]->getTypeParams().size(), 1u);
  EXPECT_TRUE(methods[2]->isStatic());
  // A free function of the deinitializer's name is any function.
  ast::ASTContext freeCtx;
  EXPECT_NE(read("(paykan-ast 1 (unit (fn \"__deinit__\" (type-params "
                 "\"T\") (params) _ (block))))",
                 freeCtx, error),
            nullptr)
      << error;
}

// A class's superclass with type arguments is a (generic-type ...) in place
// of its name, and round-trips; the instance's name as a string is no
// superclass.
TEST(Interchange, AGenericSuperclassIsAGenericType) {
  parser::ParserDriver driver("recursive-descent");
  auto path =
      std::filesystem::temp_directory_path() /
      ("paykan_interchange_super_" + std::to_string(::getpid()) + ".pkn");
  {
    std::ofstream(path) << "class Half<T> { v: T; }\n"
                           "class Full extn Half<int>;\n"
                           "class Wrap<T> extn Half<(T, T)> { w: T; }\n"
                           "class Deep extn m::Half<Half<int>, Str>;\n";
  }
  ASSERT_EQ(driver.parseFile(path.string()), 0);
  std::filesystem::remove(path);
  std::string text = write(*driver.getRoot());
  EXPECT_NE(text.find("(class @2:1-2:27 \"Full\"\n"
                      "      (generic-type @2:17-2:26 \"Half\"\n"
                      "        (named-type \"int\"))\n"
                      "      (type-params)"),
            std::string::npos)
      << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), dump(driver.getRoot()));
  EXPECT_EQ(write(*back), text);

  for (const char *super : {"Half<int>", "m::Half<Half<int>, Str>"}) {
    ast::ASTContext other;
    const std::string bad = std::string("(paykan-ast 1 (unit (class \"A\" "
                                        "\"") +
                            super + "\" (type-params) (fields) (methods))))";
    EXPECT_EQ(read(bad, other, error), nullptr) << bad;
    EXPECT_NE(error.find("a superclass with type arguments is a "
                         "(generic-type NAME TYPE...), not a name"),
              std::string::npos)
        << bad << "\n"
        << error;
  }
  ast::ASTContext plain;
  EXPECT_NE(read("(paykan-ast 1 (unit (class \"A\" \"m::Base\" "
                 "(type-params \"T\") (fields) (methods))))",
                 plain, error),
            nullptr)
      << error;
}

// An `(int ...)` value spans 64 bits (docs/plugins/ast-format.md): an int64,
// or one without a sign up to 18446744073709551615, a literal above
// INT64_MAX that the writer writes back as it reads it.  The other integer
// fields stay int64s.  Sema checks a wide literal as the frontend's
// (docs/design/bitwise.md): under a `-`, INT64_MIN's magnitude is the
// error that names `-9223372036854775807 - 1`.
TEST(ASTInterchange, IntegersSpanSixtyFourBits) {
  // `fn main() -> int { STMTS return 0; }`.
  auto mainOf = [](const std::string &stmts) {
    return "(paykan-ast 1 (unit (fn @1:1-4:2 \"main\" (type-params) (params) "
           "(named-type \"int\") (block " +
           stmts + " (return (int 0))))))";
  };
  {
    ast::ASTContext ctx;
    std::string error;
    ast::TranslationUnit *tu = read(
        mainOf("(decl (var \"u\" (named-type \"unsigned\") "
               "(int @2:15-2:35 18446744073709551615))) "
               "(decl (var \"m\" _ (int @3:7-3:27 -9223372036854775808)))"),
        ctx, error);
    ASSERT_NE(tu, nullptr) << error;
    const std::string printed = dump(tu);
    EXPECT_NE(printed.find("IntegerLiteral <2:15-2:35> 18446744073709551615\n"),
              std::string::npos)
        << printed;
    EXPECT_NE(printed.find("IntegerLiteral <3:7-3:27> -9223372036854775808\n"),
              std::string::npos)
        << printed;
    const std::string text = write(*tu);
    EXPECT_NE(text.find("(int @2:15-2:35 18446744073709551615)"),
              std::string::npos)
        << text;
    ast::ASTContext again;
    ast::TranslationUnit *back = read(text, again, error);
    ASSERT_NE(back, nullptr) << error;
    EXPECT_EQ(write(*back), text);
    EXPECT_EQ(dump(back), printed);
  }
  for (const char *bad :
       {"(expr (int 18446744073709551616))",
        "(expr (int -9223372036854775809))",
        "(expr (array-repeat (array (int 1)) 9223372036854775808))",
        "(expr (tuple-index (ident \"t\") 18446744073709551615))"}) {
    ast::ASTContext ctx;
    std::string error;
    EXPECT_EQ(read(mainOf(bad), ctx, error), nullptr) << bad;
    EXPECT_NE(error.find("not a 64-bit integer: "), std::string::npos)
        << bad << "\n"
        << error;
  }
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *tu =
      read(mainOf("(decl (var \"x\" _ (unary @2:7-2:28 neg "
                  "(int @2:8-2:28 9223372036854775808))))"),
           ctx, error);
  ASSERT_NE(tu, nullptr) << error;
  std::ostringstream diagOS;
  sema::DiagEngine diag(diagOS);
  sema::Sema sema(ctx, diag);
  EXPECT_FALSE(sema.run(tu).Ok);
  EXPECT_NE(diagOS.str().find(
                "2:8: error: the literal 9223372036854775808 does not fit in "
                "'int' (-9223372036854775808 to 9223372036854775807; write "
                "the most negative 'int' as '-9223372036854775807 - 1')"),
            std::string::npos)
      << diagOS.str();
}

// The bitwise operators are written by name (docs/plugins/ast-format.md):
// `~` is `bitnot`, never `not`, and each reads back to its operator, the
// compound assignments as the binary operators they are.
TEST(Interchange, BitwiseOperatorsRoundTrip) {
  auto parsed = parseSource(mainOf("x = (~a & b | c ^ d) << 1;\n"
                                   "  y = not p;\n"
                                   "  y = (a >> b) > c;\n"
                                   "  z &= 1; z |= 2; z ^= 3; z <<= 4; "
                                   "z >>= 5;"));
  ASSERT_NE(parsed, nullptr);
  const std::string text = write(*parsed->getRoot());
  // The text on one line, without its locations.
  const std::string bare =
      std::regex_replace(std::regex_replace(text, std::regex("\\s+"), " "),
                         std::regex("@[0-9]+:[0-9]+-[0-9]+:[0-9]+ "), "");
  const char *first =
      "(binary shl (binary bitxor (binary bitor (binary bitand (unary bitnot "
      "(ident \"a\")) (ident \"b\")) (ident \"c\")) (ident \"d\")) (int 1))";
  for (const char *form :
       {first, "(unary not (ident \"p\"))",
        "(binary gt (binary shr (ident \"a\") (ident \"b\")) (ident \"c\"))",
        "(binary bitand (ident \"z\") (int 1))",
        "(binary bitor (ident \"z\") (int 2))",
        "(binary bitxor (ident \"z\") (int 3))",
        "(binary shl (ident \"z\") (int 4))",
        "(binary shr (ident \"z\") (int 5))"})
    EXPECT_NE(bare.find(form), std::string::npos) << form << "\n" << bare;
  // `!` is still `not`, and only it.
  size_t nots = 0;
  for (size_t at = bare.find("(unary not "); at != std::string::npos;
       at = bare.find("(unary not ", at + 1))
    ++nots;
  EXPECT_EQ(nots, 1u) << bare;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), dump(parsed->getRoot()));
  EXPECT_EQ(write(*back), text);
}

// The traits a type declares in its header (docs/plugins/ast-format.md):
// `(is ...)` after the type parameters, for a class, a struct and an enum;
// a class without a body has no fields and no methods.
TEST(ASTInterchange, TraitListsRoundTrip) {
  auto parsed =
      parseSource("trait Named { view fn name() -> Str; }\n"
                  "trait Conv<T> { view fn conv(x: T) -> Self; }\n"
                  "class A is Named { view fn name() -> Str => \"a\"; }\n"
                  "class B extn A is Named & Conv<int> & int;\n"
                  "final class C<T is Showable> extn A is Conv<T>;\n"
                  "struct S is Copyable & Showable { x: int; }\n"
                  "struct P<T> is Conv<(T, int)> { v: T; }\n"
                  "enum E is Copyable { X, Y }\n"
                  "enum M<T> is Showable { Just(v: T), Nothing }\n"
                  "class Plain { n: int; }\n"
                  "fn main() -> int { return 0; }\n");
  ASSERT_NE(parsed, nullptr);
  const std::string text = write(*parsed->getRoot());
  for (const char *form :
       {"(class @4:1-4:43 \"B\" \"A\"\n      (type-params)\n      (is\n"
        "        (named-type @4:19-4:24 \"Named\")\n"
        "        (generic-type @4:27-4:36 \"Conv\"\n",
        // A builtin type's name keeps its position, for Sema's message.
        "        (named-type @4:39-4:42 \"int\"))\n      (fields)\n"
        "      (methods))",
        "(struct @6:1-6:44 \"S\"\n      (type-params)\n      (is\n"
        "        (named-type @6:13-6:21 \"Copyable\")\n"
        "        (named-type @6:24-6:32 \"Showable\"))\n",
        "(enum @8:1-8:28 \"E\"\n      (is\n"
        "        (named-type @8:11-8:19 \"Copyable\")) \"X\" \"Y\")",
        "(enum @9:1-9:46 \"M\"\n      (type-params \"T\")\n      (is\n"})
    EXPECT_NE(text.find(form), std::string::npos) << form << "\n" << text;
  // A type without a list writes none.
  EXPECT_NE(text.find("(class @10:1-10:24 \"Plain\" \"\"\n      (type-params)\n"
                      "      (fields"),
            std::string::npos)
      << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), dump(parsed->getRoot()));
  EXPECT_EQ(write(*back), text);
  const auto &list = back->getClassDecls()[1]->getTraits();
  ASSERT_EQ(list.size(), 3u);
  EXPECT_EQ(list[2]->getLocation().getColumnStart(), 39u);
  EXPECT_EQ(ast::typeName(list[2]), "int");
}

// An opt-out entry of an `is` list (#482) is `(not TYPE)`, and reads back
// as one.
TEST(ASTInterchange, AnOptOutEntryIsANot) {
  auto parsed = parseSource("struct H is Cloneable & !Copyable { x: int; }\n"
                            "enum M is !Showable { A }\n"
                            "class C is !Sendable;\n"
                            "fn main() -> int { return 0; }\n");
  ASSERT_NE(parsed, nullptr);
  const std::string text = write(*parsed->getRoot());
  for (const char *form :
       {"(is\n        (named-type @1:13-1:22 \"Cloneable\")\n"
        "        (not\n          (named-type @1:26-1:34 \"Copyable\")))",
        "(is\n        (not\n          (named-type @2:12-2:20 "
        "\"Showable\"))) \"A\")",
        "(is\n        (not\n          (named-type @3:13-3:21 "
        "\"Sendable\")))"})
    EXPECT_NE(text.find(form), std::string::npos) << form << "\n" << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), dump(parsed->getRoot()));
  EXPECT_EQ(write(*back), text);
  EXPECT_EQ(back->getStructDecls()[0]->getNegatedTraits(),
            (std::vector<bool>{false, true}));
  for (const char *bad : {"(class \"C\" \"\" (type-params) (is (not)) "
                          "(fields) (methods))",
                          "(class \"C\" \"\" (type-params) (is (not "
                          "(named-type \"A\") (named-type \"B\"))) "
                          "(fields) (methods))"}) {
    ast::ASTContext c2;
    std::string err;
    EXPECT_EQ(read(std::string("(paykan-ast 1 (unit ") + bad + "))", c2, err),
              nullptr)
        << bad;
    EXPECT_NE(err.find("(not) holds one trait"), std::string::npos) << err;
  }
}

// A declaration written with `;` in place of its body (docs/grammar.md
// section 4) has no members: `(methods)` for a trait and a block, `(fields)`
// and `(methods)` for a class.
TEST(ASTInterchange, DeclarationsWithoutABodyRoundTrip) {
  auto parsed = parseSource("trait Tag;\n"
                            "trait Keyed<K>;\n"
                            "class A { n: int; }\n"
                            "class B extn A;\n"
                            "class Box<T> { v: T; }\n"
                            "impl Tag for B;\n"
                            "impl Keyed<int> for A;\n"
                            "impl Cloneable for Box<T is Cloneable>;\n"
                            "fn main() -> int { return 0; }\n");
  ASSERT_NE(parsed, nullptr);
  const std::string text = write(*parsed->getRoot());
  for (const char *form :
       {"(trait @1:1-1:11 \"Tag\"\n      (type-params)\n      (methods))",
        "(trait @2:1-2:16 \"Keyed\"\n      (type-params \"K\")\n"
        "      (methods))",
        "(class @4:1-4:16 \"B\" \"A\"\n      (type-params)\n      (fields)\n"
        "      (methods))",
        "(impl @6:1-6:16 \"B\"\n      (for\n"
        "        (named-type @6:6-6:9 \"Tag\"))\n      (methods))"})
    EXPECT_NE(text.find(form), std::string::npos) << form << "\n" << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), dump(parsed->getRoot()));
  EXPECT_EQ(write(*back), text);
  ASSERT_EQ(back->getImplDecls().size(), 3u);
  for (const ast::ImplDecl *im : back->getImplDecls())
    EXPECT_TRUE(im->getMethods().empty());
  EXPECT_EQ(back->getImplDecls()[2]->getTypeParamBounds().size(), 1u);
}

// The blocks Sema makes from the lists are not the program's: a unit
// written after Sema has its lists and no block for them.
TEST(ASTInterchange, TheListsBlocksAreNotWritten) {
  auto parsed = parseSource("trait Named { view fn name() -> Str; }\n"
                            "trait Marker;\n"
                            "class A is Named & Marker { n: int; }\n"
                            "impl A { view fn name() -> Str => \"a\"; }\n"
                            "struct S is Marker & Copyable { x: int; }\n"
                            "impl Marker for A;\n"
                            "fn main() -> int { return 0; }\n");
  ASSERT_NE(parsed, nullptr);
  std::ostringstream diags;
  sema::DiagEngine diag(diags);
  sema::Sema sema(parsed->getASTContext(), diag, "", parsed->getFrontendName());
  ASSERT_TRUE(sema.run(parsed->getRoot()).Ok) << diags.str();
  EXPECT_GT(parsed->getRoot()->getImplDecls().size(), 2u);
  const std::string after = write(*parsed->getRoot());
  size_t impls = 0;
  for (size_t at = after.find("(impl "); at != std::string::npos;
       at = after.find("(impl ", at + 1))
    ++impls;
  EXPECT_EQ(impls, 2u) << after;
  EXPECT_NE(after.find("(is\n"), std::string::npos) << after;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(after, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(back->getImplDecls().size(), 2u);
}

// The reader makes the checks the grammar makes of a list.
TEST(ASTInterchange, TraitListChecks) {
  struct Case {
    const char *Unit;
    const char *Error;
  };
  for (const Case &c : {
           Case{"(struct \"S\" (type-params) (is) (fields (var \"x\" "
                "(named-type \"int\") _)))",
                "(is) needs at least one trait"},
           Case{"(class \"C\" \"\" (type-params) (is (int 1)) (fields) "
                "(methods))",
                "(int ...) is not a type"},
           Case{"(enum \"E\" (is \"Named\") (variant \"X\"))",
                "expected a trait: (named-type ...), (generic-type ...) or "
                "(not ...)"},
       }) {
    ast::ASTContext ctx;
    std::string error;
    EXPECT_EQ(
        read(std::string("(paykan-ast 1 (unit ") + c.Unit + "))", ctx, error),
        nullptr)
        << c.Unit;
    EXPECT_NE(error.find(c.Error), std::string::npos)
        << c.Unit << ": " << error;
  }
  // Each place a list goes reads.
  for (const char *good :
       {"(struct \"S\" (type-params \"T\") (is (generic-type \"Conv\" "
        "(named-type \"T\"))) (fields (var \"x\" (named-type \"int\") _)))",
        "(class \"C\" \"A\" (type-params) (is (named-type \"Named\") "
        "(named-type \"int\")) (fields) (methods))",
        "(enum \"E\" (type-params \"T\") (is (named-type \"Showable\")) "
        "\"X\")"}) {
    ast::ASTContext ctx;
    std::string error;
    EXPECT_NE(
        read(std::string("(paykan-ast 1 (unit ") + good + "))", ctx, error),
        nullptr)
        << good << ": " << error;
  }
}

// `target op= e` on a field or an element is the assignment of `target op e`
// with a trailing `(compound)`, whose target is evaluated once
// (docs/plugins/ast-format.md); a variable's, and the assignment written
// out, have none.  The reader takes the mark only after a value that is
// such a binary, its left operand the target as the target is written.
TEST(Interchange, CompoundAssignmentsRoundTrip) {
  auto parsed = parseSource(mainOf("p.x += 1; xs[f(i)][0] -= 2; t.0 *= 3; "
                                   "z <<= 1; p.x = p.x + 1;"));
  ASSERT_NE(parsed, nullptr);
  const std::string text = write(*parsed->getRoot());
  size_t marks = 0;
  for (size_t at = text.find("(compound)"); at != std::string::npos;
       at = text.find("(compound)", at + 1))
    ++marks;
  EXPECT_EQ(marks, 3u) << text;
  ast::ASTContext ctx;
  std::string error;
  ast::TranslationUnit *back = read(text, ctx, error);
  ASSERT_NE(back, nullptr) << error;
  EXPECT_EQ(dump(back), dump(parsed->getRoot()));
  EXPECT_EQ(write(*back), text);

  struct Case {
    const char *Stmt;
    const char *Error;
  };
  const char *notCompound = "a (compound) assignment's value is a binary of "
                            "add, sub, mul, div, mod, bitand, bitor, bitxor, "
                            "shl or shr whose left operand is its target";
  for (const Case &c : {
           Case{"(member-assign (ident \"p\") \"x\" (int 1) (compound))",
                notCompound},
           Case{"(member-assign (ident \"p\") \"x\" (binary add (member "
                "(ident \"p\") \"y\") (int 1)) (compound))",
                notCompound},
           Case{"(member-assign (ident \"p\") \"x\" (binary add (member "
                "(ident \"q\") \"x\") (int 1)) (compound))",
                notCompound},
           Case{"(member-assign (ident \"p\") \"x\" (binary lt (member "
                "(ident \"p\") \"x\") (int 1)) (compound))",
                notCompound},
           Case{"(subscript-assign (ident \"a\") (call \"f\" (type-args)) "
                "(binary add (subscript (ident \"a\") (call \"g\" "
                "(type-args))) (int 1)) (compound))",
                notCompound},
           Case{"(subscript-assign (ident \"a\") (int 0) (binary add "
                "(subscript (ident \"a\") (int 0)) (int 1)) (compound 1))",
                "(compound) takes no fields"},
       }) {
    ast::ASTContext c2;
    EXPECT_EQ(read(mainAst(c.Stmt), c2, error), nullptr) << c.Stmt;
    EXPECT_NE(error.find(c.Error), std::string::npos)
        << c.Stmt << ": " << error;
  }
  // A variable's is no compound: what is evaluated twice is the variable.
  ast::ASTContext c3;
  EXPECT_EQ(read(mainAst("(assign (ident \"z\") (binary add (ident \"z\") "
                         "(int 1)) (compound))"),
                 c3, error),
            nullptr);
  // The target as written, locations aside, and a tuple's element.
  for (const char *good :
       {"(subscript-assign @1:1-1:9 (ident @1:1-1:2 \"a\") (call \"f\" "
        "(type-args)) (binary add (subscript (ident \"a\") (call @2:1-2:3 "
        "\"f\" (type-args))) (int 1)) (compound))",
        "(member-assign (ident \"t\") \"0\" (binary mul (tuple-index (ident "
        "\"t\") 0) (int 3)) (compound))"}) {
    ast::ASTContext c4;
    EXPECT_NE(read(mainAst(good), c4, error), nullptr) << good << ": " << error;
  }
}
