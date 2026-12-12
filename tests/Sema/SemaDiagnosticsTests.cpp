// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// The diagnostics Sema reports, as something other than a terminal reads
// them: the structured record of every one (Sema::getDiagnostics), beside
// the text the engine prints for it.

#include "TestUtils.h"
#include <gtest/gtest.h>

#include <sstream>
#include <string>
#include <vector>

using namespace paykan::test;

// Sema records every diagnostic it reports, each with its level, a location
// and the message as it is printed, and counts exactly the errors among
// them: a tool can read the record instead of parsing the text.
TEST(SemaDiagnostics, EveryDiagnosticIsRecordedBesideTheTextItPrints) {
  auto [parseOk, driver] = parse("fn main() -> int {\n"
                                 "  let x: int = zz;\n"
                                 "  return 0;\n"
                                 "}\n");
  ASSERT_TRUE(parseOk);

  std::ostringstream os;
  paykan::sema::DiagEngine diag(os);
  diag.setSourceInfo(driver->getCurrentFile(), &driver->getSourceLines());
  paykan::sema::Sema sema(driver->getASTContext(), diag, "",
                          driver->getFrontendName());
  const auto ctx = sema.run(driver->getRoot());

  EXPECT_FALSE(ctx.Ok);
  EXPECT_TRUE(sema.hasErrors());

  const std::vector<paykan::sema::Diagnostic> &ds = sema.getDiagnostics();
  ASSERT_FALSE(ds.empty());

  // The count is the errors among the records; warnings and notes are kept
  // but not counted.
  unsigned errors = 0;
  for (const paykan::sema::Diagnostic &d : ds)
    if (d.Level == paykan::sema::Diagnostic::Error)
      ++errors;
  EXPECT_EQ(sema.getErrorCount(), errors);
  EXPECT_GT(errors, 0u);

  // The first error is about the undeclared name on its line, and the text
  // the engine printed says the same.
  const paykan::sema::Diagnostic *first = nullptr;
  for (const paykan::sema::Diagnostic &d : ds)
    if (d.Level == paykan::sema::Diagnostic::Error) {
      first = &d;
      break;
    }
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(first->Loc.getLineStart(), 2u);
  EXPECT_NE(first->Message.find("'zz'"), std::string::npos) << first->Message;
  EXPECT_NE(os.str().find(first->Message), std::string::npos) << os.str();
}
