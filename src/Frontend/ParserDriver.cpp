// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0

#include "ParserDriver.h"

#include "paykan/Frontend.h"
#include "paykan/frontends/RecursiveDescent.h"

#include <cerrno>
#include <cstdio>
#include <cstring> // strerror
#include <filesystem>
#include <iostream>
#include <memory>
#include <sstream>
#include <system_error>
#include <vector>

namespace paykan {
namespace parser {

struct ParserDriver::Impl {
  /// Arena that owns all AST nodes created during parsing.
  ast::ASTContext Ctx;
  /// Root of the parsed AST (owned by Ctx).
  ast::TranslationUnit *Root = nullptr;
  /// The name of the file being parsed.
  std::string CurFile;
  /// Source split by lines for downstream diagnostics.
  std::vector<std::string> SourceLines;
  /// Number of syntax errors encountered during parsing.
  unsigned ErrorCount = 0;
  /// Diagnostic engine attached by the caller, or nullptr.
  sema::DiagEngine *Diags = nullptr;
};

ParserDriver::ParserDriver() : PImpl(std::make_unique<Impl>()) {}

ParserDriver::~ParserDriver() = default;

/// What parseFile and dumpTokens share: the file's text.
struct ParserDriver::Prepared {
  std::string Source;
};

int ParserDriver::parseFile(const std::string &filename) {
  Impl &im = *PImpl;
  im.Root = nullptr;

  // Diagnostics go to the attached engine when there is one (the same channel
  // as every other compiler diagnostic) and to stderr otherwise.  Either way
  // they carry this file's name and lines, so syntax errors print in the
  // clang-style snippet format.
  sema::DiagEngine fallback(std::cerr);
  sema::DiagEngine &diag = im.Diags ? *im.Diags : fallback;
  if (!im.Diags)
    fallback.setSourceInfo(filename, &im.SourceLines);

  Prepared p;
  if (!prepare(filename, diag, p))
    return 1;

  frontend::recursive_descent::ParseOutput out =
      frontend::recursive_descent::parseSource(im.Ctx, p.Source, &diag);
  im.Root = out.Root;
  im.ErrorCount = out.ErrorCount;
  return (im.Root == nullptr || im.ErrorCount > 0) ? 1 : 0;
}

int ParserDriver::dumpTokens(const std::string &filename, std::ostream &os) {
  Impl &im = *PImpl;
  sema::DiagEngine fallback(std::cerr);
  sema::DiagEngine &diag = im.Diags ? *im.Diags : fallback;
  if (!im.Diags)
    fallback.setSourceInfo(filename, &im.SourceLines);

  Prepared p;
  if (!prepare(filename, diag, p))
    return 1;
  // The lexer reports lexical errors through diag, so they carry the file's
  // name and lines as syntax errors do; any of them fails the dump.  The
  // listing is complete whatever they are: the bad bytes are skipped.
  unsigned before = diag.getErrorCount();
  frontend::recursive_descent::dumpTokens(p.Source, os, &diag);
  im.ErrorCount = diag.getErrorCount() - before;
  return im.ErrorCount > 0 ? 1 : 0;
}

/// Read @p filename into @p out.  On failure reports the reason through
/// @p diag (counting it as an error) and returns false.
bool ParserDriver::prepare(const std::string &filename, sema::DiagEngine &diag,
                           Prepared &out) {
  Impl &im = *PImpl;
  im.CurFile = filename;
  im.ErrorCount = 0;
  im.SourceLines.clear();

  auto fail = [&](const std::string &msg) {
    ++im.ErrorCount;
    diag.error(ast::SourceLocation(), msg);
    return false;
  };

  // The file by the name its diagnostics give it (an import's path as it
  // is shown from where paykan runs), else as given.
  const std::string &shown =
      diag.getSourceName().empty() ? filename : diag.getSourceName();

  // Read the whole file; the parser works on the text.  A file that cannot
  // be opened is a diagnostic with no location (there is no source to point
  // at) and a failed parse; library code never exit()s the process.
  //
  // A directory opens fine as an ifstream but its first read throws
  // std::ios_base::failure, which aborts the exception-free compiler (#120).
  // So a directory is refused up front, and the file is read with stdio,
  // whose read errors are reported rather than thrown.
  std::error_code ec;
  if (std::filesystem::is_directory(filename, ec))
    return fail("'" + shown + "' is a directory, not a source file");
  errno = 0;
  std::unique_ptr<std::FILE, int (*)(std::FILE *)> in(
      std::fopen(filename.c_str(), "rb"), &std::fclose);
  if (!in)
    return fail("cannot open '" + shown + "': " + std::strerror(errno));
  // At most frontend::kMaxSourceBytes: a regular file larger than that is
  // refused before it is read, and a pipe or a device (/dev/stdin, `<(...)`,
  // /dev/zero) is read only until it gives more.
  const std::string tooLarge =
      "'" + shown + "' is too large for a source file (more than " +
      std::to_string(frontend::kMaxSourceBytes >> 20) + " MiB)";
  if (std::filesystem::is_regular_file(filename, ec) &&
      std::filesystem::file_size(filename, ec) > frontend::kMaxSourceBytes &&
      !ec)
    return fail(tooLarge);
  // A short read is the end of the file or an error (checked below): the
  // stream is not read again after either.  The buffer is on the heap: an
  // import is parsed in its importer's Sema, so the stack is the import
  // chain's.
  constexpr size_t kChunk = size_t{1} << 16;
  std::vector<char> buf(kChunk);
  size_t n;
  do {
    n = std::fread(buf.data(), 1, kChunk, in.get());
    if (out.Source.size() + n > frontend::kMaxSourceBytes)
      return fail(tooLarge);
    out.Source.append(buf.data(), n);
  } while (n == kChunk);
  if (std::ferror(in.get()))
    return fail("cannot read '" + shown + "': " + std::strerror(errno));

  std::istringstream lines(out.Source);
  std::string line;
  while (std::getline(lines, line))
    im.SourceLines.push_back(line);
  return true;
}

ast::TranslationUnit *ParserDriver::getRoot() { return PImpl->Root; }

ast::ASTContext &ParserDriver::getASTContext() { return PImpl->Ctx; }

unsigned ParserDriver::getErrorCount() const { return PImpl->ErrorCount; }

const std::string &ParserDriver::getCurrentFile() const {
  return PImpl->CurFile;
}

const std::vector<std::string> &ParserDriver::getSourceLines() const {
  return PImpl->SourceLines;
}

void ParserDriver::setDiagEngine(sema::DiagEngine *diag) {
  PImpl->Diags = diag;
}

} // namespace parser
} // namespace paykan
