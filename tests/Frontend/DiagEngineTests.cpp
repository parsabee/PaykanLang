// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// The diagnostic engine's own state: what it counts, what it records, what
// it prints, the error limit shared by the engines of one compilation, a
// muted stretch, and the debug-build guard against reporting one
// diagnostic twice.

#include "DiagEngine.h"

#include <gtest/gtest.h>

#include <sstream>
#include <string>
#include <vector>

namespace {

using paykan::ast::SourceLocation;
using paykan::sema::DiagEngine;
using paykan::sema::Diagnostic;

// A location on line @p line, as a construct of two characters.
SourceLocation at(size_t line) { return SourceLocation(line, 1, line, 3); }

} // namespace

// Errors are counted; warnings and notes are not.
TEST(DiagEngine, OnlyErrorsAreCounted) {
  std::ostringstream os;
  DiagEngine diag(os);
  EXPECT_FALSE(diag.hasErrors());
  EXPECT_EQ(diag.getErrorCount(), 0u);

  diag.warning(at(1), "a warning");
  diag.note(at(2), "a note");
  EXPECT_FALSE(diag.hasErrors());
  EXPECT_EQ(diag.getErrorCount(), 0u);

  diag.error(at(3), "an error");
  EXPECT_TRUE(diag.hasErrors());
  EXPECT_EQ(diag.getErrorCount(), 1u);

  diag.error(at(4), "another");
  EXPECT_TRUE(diag.hasErrors());
  EXPECT_EQ(diag.getErrorCount(), 2u);
}

// Every diagnostic is recorded with its level, its location and the message
// as it is printed: the articles are chosen once, on the way in.
TEST(DiagEngine, EachDiagnosticIsRecordedAsItIsPrinted) {
  std::ostringstream os;
  DiagEngine diag(os);
  diag.error(SourceLocation(3, 7, 3, 9), "'x' is a 'int'");
  diag.warning(at(5), "a 'Node' is unused");
  diag.note(at(6), "declared a 'Obj' here");

  const std::vector<Diagnostic> &ds = diag.getDiagnostics();
  ASSERT_EQ(ds.size(), 3u);

  EXPECT_EQ(ds[0].Level, Diagnostic::Error);
  EXPECT_EQ(ds[0].Message, "'x' is an 'int'");
  EXPECT_EQ(ds[0].Loc.getLineStart(), 3u);
  EXPECT_EQ(ds[0].Loc.getColumnStart(), 7u);
  EXPECT_EQ(ds[0].Loc.getColumnEnd(), 9u);

  EXPECT_EQ(ds[1].Level, Diagnostic::Warning);
  EXPECT_EQ(ds[1].Message, "a 'Node' is unused");

  EXPECT_EQ(ds[2].Level, Diagnostic::Note);
  EXPECT_EQ(ds[2].Message, "declared an 'Obj' here");
}

// A muted stretch is recorded and counted, so that whatever tests for an
// error sees one, but nothing is printed; unmute drops it, as if it had
// never been reported.
TEST(DiagEngine, AMutedStretchIsCountedButNotPrinted) {
  std::ostringstream os;
  DiagEngine diag(os);
  diag.error(at(1), "printed");
  const std::string before = os.str();
  EXPECT_FALSE(diag.isMuted());

  const DiagEngine::Mark m = diag.mute();
  EXPECT_TRUE(diag.isMuted());
  diag.error(at(2), "muted");
  EXPECT_EQ(diag.getErrorCount(), 2u); // a muted error is still counted
  diag.warning(at(3), "muted too");
  EXPECT_EQ(diag.getErrorCount(), 2u); // a muted warning still is not
  EXPECT_EQ(diag.getDiagnostics().size(), 3u);
  EXPECT_EQ(os.str(), before);

  diag.unmute(m);
  EXPECT_FALSE(diag.isMuted());
  EXPECT_EQ(diag.getErrorCount(), 1u);
  ASSERT_EQ(diag.getDiagnostics().size(), 1u);
  EXPECT_EQ(diag.getDiagnostics()[0].Message, "printed");
  EXPECT_EQ(os.str(), before);
}

// Once the limit's errors are out, the next error is replaced by the note
// and nothing more is printed, though every diagnostic is still counted and
// recorded.
TEST(DiagEngine, TheErrorLimitStopsPrintingButNotCounting) {
  std::ostringstream os;
  DiagEngine diag(os);
  diag.setErrorLimit(2);
  diag.error(at(1), "one");
  diag.error(at(2), "two");
  diag.error(at(3), "three");
  diag.error(at(4), "four");

  const std::string out = os.str();
  EXPECT_NE(out.find("one"), std::string::npos) << out;
  EXPECT_NE(out.find("two"), std::string::npos) << out;
  EXPECT_NE(out.find("note: stopping after 2 errors, the error limit "
                     "(--error-limit=N sets it, and --error-limit=0 shows "
                     "every error)\n"),
            std::string::npos)
      << out;
  EXPECT_EQ(out.find("three"), std::string::npos) << out;
  EXPECT_EQ(out.find("four"), std::string::npos) << out;

  EXPECT_EQ(diag.getErrorCount(), 4u);
  EXPECT_EQ(diag.getDiagnostics().size(), 4u);
}

// The note says "error" of a limit of one.
TEST(DiagEngine, ALimitOfOneErrorIsSaidInTheSingular) {
  std::ostringstream os;
  DiagEngine diag(os);
  diag.setErrorLimit(1);
  diag.error(at(1), "one");
  diag.error(at(2), "two");
  EXPECT_NE(os.str().find("note: stopping after 1 error, the error limit"),
            std::string::npos)
      << os.str();
}

// The default, and --error-limit=0, is no limit.
TEST(DiagEngine, ALimitOfZeroPrintsEveryError) {
  for (bool setIt : {false, true}) {
    std::ostringstream os;
    DiagEngine diag(os);
    if (setIt)
      diag.setErrorLimit(0);
    for (size_t i = 1; i <= 50; ++i)
      diag.error(at(i), "error " + std::to_string(i));
    EXPECT_EQ(os.str().find("the error limit"), std::string::npos) << os.str();
    EXPECT_NE(os.str().find("error 50"), std::string::npos) << os.str();
    EXPECT_EQ(diag.getErrorCount(), 50u);
  }
}

// Past the limit nothing is printed: a warning or a note after it is
// recorded, and silent.
TEST(DiagEngine, PastTheLimitEvenWarningsAndNotesAreSilent) {
  std::ostringstream os;
  DiagEngine diag(os);
  diag.setErrorLimit(1);
  diag.error(at(1), "one");
  diag.error(at(2), "two"); // the note
  const std::string before = os.str();
  diag.warning(at(3), "a late warning");
  diag.note(at(4), "a late note");
  EXPECT_EQ(os.str(), before);
  EXPECT_EQ(diag.getDiagnostics().size(), 4u);
}

// An imported module's file reports through an engine of its own, whose
// errors count against the same limit.
TEST(DiagEngine, SharedEnginesCountAgainstOneLimit) {
  std::ostringstream mainOS, importedOS;
  DiagEngine mainDiag(mainOS);
  DiagEngine imported(importedOS);
  mainDiag.setErrorLimit(2);
  imported.shareErrorLimit(mainDiag);

  mainDiag.error(at(1), "in the program");
  imported.error(at(2), "in the module");
  imported.error(at(3), "past the limit");

  EXPECT_NE(mainOS.str().find("in the program"), std::string::npos);
  EXPECT_NE(importedOS.str().find("in the module"), std::string::npos);
  EXPECT_NE(importedOS.str().find("note: stopping after 2 errors"),
            std::string::npos)
      << importedOS.str();
  EXPECT_EQ(importedOS.str().find("past the limit"), std::string::npos);

  // Each engine still counts its own.
  EXPECT_EQ(mainDiag.getErrorCount(), 1u);
  EXPECT_EQ(imported.getErrorCount(), 2u);
}

// The file and lines a diagnostic is shown against are the engine's, and
// change with the file.
TEST(DiagEngine, TheSourceInfoIsTheEnginesAndChangesWithTheFile) {
  const std::vector<std::string> first = {"let x = 1;"};
  const std::vector<std::string> second = {"let y = 2;"};
  std::ostringstream os;
  DiagEngine diag(os);
  EXPECT_EQ(diag.getSourceName(), "");
  EXPECT_EQ(diag.getSourceLines(), nullptr);

  diag.setSourceInfo("a.pkn", &first);
  EXPECT_EQ(diag.getSourceName(), "a.pkn");
  EXPECT_EQ(diag.getSourceLines(), &first);
  diag.error(SourceLocation(1, 5, 1, 6), "in the first file");

  diag.setSourceInfo("b.pkn", &second);
  EXPECT_EQ(diag.getSourceName(), "b.pkn");
  EXPECT_EQ(diag.getSourceLines(), &second);
  diag.error(SourceLocation(1, 5, 1, 6), "in the second file");

  EXPECT_NE(os.str().find("a.pkn:1:5: error: in the first file"),
            std::string::npos)
      << os.str();
  EXPECT_NE(os.str().find("b.pkn:1:5: error: in the second file"),
            std::string::npos)
      << os.str();
}

// A diagnostic with no location is printed without a place.
TEST(DiagEngine, ADiagnosticWithNoLocationIsPrintedWithoutAPlace) {
  const std::vector<std::string> lines = {"let x = 1;"};
  std::ostringstream os;
  DiagEngine diag(os);
  diag.setSourceInfo("a.pkn", &lines);
  diag.error(SourceLocation(), "no place");
  EXPECT_EQ(os.str(), "error: no place\n");
}

// The engine's stream is the one it was given.
TEST(DiagEngine, TheStreamIsTheOneItWasGiven) {
  std::ostringstream os;
  DiagEngine diag(os);
  EXPECT_EQ(&diag.getOS(), &os);
}

// A group whose error or warning has no location, and any group while the
// locations are not exact (a frontend plugin whose AST carries coarse
// locations, docs/plugins/ast-format.md), is not checked: the same report
// about two constructs that share one location is no repeat.
TEST(DiagEngine, AnUncheckedGroupMayRepeat) {
  const SourceLocation a(4, 7, 4, 26);
  std::ostringstream os;
  DiagEngine diag(os);
  diag.error(SourceLocation(), "msg");
  diag.error(SourceLocation(), "msg");
  diag.setExactLocations(false);
  diag.error(a, "msg");
  diag.error(a, "msg");
  EXPECT_EQ(diag.getErrorCount(), 4u);
}

// The same message at another location, the same error with different notes
// after it (once per instantiation, each with its own note) and the same
// message at another severity are each a group of their own.
TEST(DiagEngine, ADifferentGroupIsNoRepeat) {
  const SourceLocation a(4, 7, 4, 26), b(5, 7, 5, 26);
  std::ostringstream os;
  DiagEngine diag(os);
  diag.error(a, "msg");
  diag.note(b, "in instantiation of 'g<int>' requested here");
  diag.error(a, "msg"); // other notes: a distinct group
  diag.note(b, "in instantiation of 'g<Str>' requested here");
  diag.error(b, "msg");   // another location
  diag.warning(a, "msg"); // another severity
  EXPECT_EQ(diag.getErrorCount(), 3u);
}

// The guard (#112) is an assertion in the library, so it needs a library
// built with assertions: PAYKAN_TEST_LIBRARY_NDEBUG marks an installed one
// built without (paykan_add_frontend_tests).
#if !defined(NDEBUG) && !defined(PAYKAN_TEST_LIBRARY_NDEBUG)
// Reporting the same group twice is a compiler bug -- a construct resolved
// and reported more than once -- so it aborts rather than being quietly
// deduplicated.  A repeated group is caught when it is closed: by the next
// error, or by the engine's destructor.
TEST(DiagEngineDeathTest, TheSameGroupTwiceIsACompilerBug) {
  const SourceLocation a(4, 7, 4, 26), b(5, 7, 5, 26);
  EXPECT_DEATH(
      {
        std::ostringstream os;
        DiagEngine diag(os);
        diag.error(a, "msg");
        diag.error(a, "msg");
        diag.error(b, "next"); // closes the repeated group
      },
      "the same diagnostic was reported twice");
  EXPECT_DEATH(
      {
        std::ostringstream os;
        DiagEngine diag(os);
        diag.error(a, "msg");
        diag.error(a, "msg");
      }, // closed by the destructor
      "the same diagnostic was reported twice");
}

// The notes of a group are part of it: the same error with the same note
// after it is the same report.
TEST(DiagEngineDeathTest, AGroupIsTheErrorAndItsNotes) {
  EXPECT_DEATH(
      {
        std::ostringstream os;
        DiagEngine diag(os);
        diag.error(at(1), "shared");
        diag.note(at(2), "in an instantiation");
        diag.error(at(1), "shared");
        diag.note(at(2), "in an instantiation");
      },
      "the same diagnostic was reported twice");
}
#endif
