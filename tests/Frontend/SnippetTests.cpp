// Copyright (c) 2026 Parsa Bagheri
// SPDX-License-Identifier: Apache-2.0
// The source snippet the diagnostic engine prints under a diagnostic: the
// caret's line and the lines around it, a window of a long line, the caret
// under its character and the underline over the location's characters.  A
// character is a UTF-8 code point, and so is each byte that is in no code
// point (invalid UTF-8, which a terminal shows as one character a byte).

#include "DiagEngine.h"

#include <gtest/gtest.h>

#include <sstream>
#include <string>
#include <vector>

namespace {

// What @p diag prints for one error over the characters [column, endColumn)
// of line @p line of @p lines.
std::string snippetSpan(const std::vector<std::string> &lines, size_t line,
                        size_t column, size_t endColumn) {
  std::ostringstream os;
  paykan::sema::DiagEngine diag(os);
  diag.setSourceInfo("f.ast", &lines);
  diag.error(paykan::ast::SourceLocation(line, column, line, endColumn),
             "use of undeclared variable 'zz'");
  return os.str();
}

// The same, over the two characters at @p column.
std::string snippet(const std::vector<std::string> &lines, size_t line,
                    size_t column) {
  return snippetSpan(lines, line, column, column + 2);
}

// The diagnostic's own line, before the snippet.
std::string head(size_t line, size_t column) {
  return "f.ast:" + std::to_string(line) + ":" + std::to_string(column) +
         ": error: use of undeclared variable 'zz'\n";
}

// A line of @p n copies of @p ch.
std::string rep(const std::string &ch, size_t n) {
  std::string out;
  out.reserve(ch.size() * n);
  for (size_t i = 0; i < n; ++i)
    out += ch;
  return out;
}

// The characters the UTF-8 walk has to tell apart.  A lead byte's parity
// matters: the engine reads a length from the lead's high bits, and an odd
// lead catches a mask that is one bit wrong.
const std::string kAcute = "\xc3\xa9";        // U+00E9, two bytes
const std::string kHiraA = "\xe3\x81\x82";    // U+3042, three bytes, lead 0xE3
const std::string kGrin = "\xf0\x9f\x98\x80"; // U+1F600, four bytes, lead 0xF0
const std::string kTag = "\xf3\xa0\x80\x80";  // U+E0000, four bytes, lead 0xF3
const std::string kStray = "\xa9";            // starts no character
const std::string kBadLead = "\xf8";          // starts no code point

// A long line of one multi-byte character, the caret on the character at
// index 100.  The window is 120 characters wide counting the two ellipses,
// so 114 of the line stand between them; it is cut at a character's start,
// and the caret stands under its character, half the window in.
void checkMultiByteWindow(const std::string &ch) {
  const std::vector<std::string> lines = {rep(ch, 200)};
  const size_t column = 100 * ch.size() + 1;
  EXPECT_EQ(snippet(lines, 1, column), head(1, column) + "  1 | ..." +
                                           rep(ch, 114) + "...\n    | " +
                                           std::string(3 + 60, ' ') + "^\n")
      << "for a " << ch.size() << "-byte character";
}

} // namespace

// A line that fits is shown whole, with the line before and the line after
// it beside it, the caret under its character and the underline over the
// rest of the location's characters.
TEST(Snippet, AShortLineIsShownWithTheLinesAroundIt) {
  const std::vector<std::string> lines = {"let a = 1;", "let b = zz;",
                                          "let c = 3;"};
  EXPECT_EQ(snippet(lines, 2, 9), head(2, 9) + "  1 | let a = 1;\n"
                                               "  2 | let b = zz;\n"
                                               "    |         ^~\n"
                                               "  3 | let c = 3;\n");
}

// A tab before the caret is printed as a tab under itself, so the caret
// stays under its character however wide the terminal shows a tab.
TEST(Snippet, ATabIsPrintedAsATabUnderItself) {
  const std::vector<std::string> lines = {"\tb = zz;"};
  EXPECT_EQ(snippet(lines, 1, 6),
            head(1, 6) + "  1 | \tb = zz;\n    | \t    ^~\n");
}

// A caret in the middle of a character stands at that character's start.
TEST(Snippet, ACaretInsideACharacterStandsAtItsStart) {
  const std::vector<std::string> lines = {"a" + kGrin + "b"};
  // Column 5 is the last of the four bytes of U+1F600.
  EXPECT_EQ(snippetSpan(lines, 1, 5, 7),
            head(1, 5) + "  1 | a" + kGrin + "b\n    |  ^~\n");
}

// A byte that is in no code point is one character: a continuation byte
// that no lead byte of its own reaches stands on its own.
TEST(Snippet, AStrayContinuationByteIsOneCharacter) {
  const std::vector<std::string> lines = {"a" + kAcute + kStray + "b"};
  // The stray byte is the third character, so the caret is 2 characters in.
  EXPECT_EQ(snippetSpan(lines, 1, 4, 6),
            head(1, 4) + "  1 | a" + kAcute + kStray + "b\n    |   ^~\n");
}

// A three-byte character is one character, whichever lead byte it has.
TEST(Snippet, AThreeByteCharacterIsOneCharacter) {
  const std::vector<std::string> lines = {"a" + kHiraA + "b"};
  // The caret is on 'b', two characters in.
  EXPECT_EQ(snippetSpan(lines, 1, 5, 6),
            head(1, 5) + "  1 | a" + kHiraA + "b\n    |   ^\n");
}

// A four-byte character with an odd lead byte is one character too.
TEST(Snippet, AFourByteCharacterWithAnOddLeadIsOneCharacter) {
  const std::vector<std::string> lines = {"a" + kTag + "b"};
  // The caret is on 'b', two characters in.
  EXPECT_EQ(snippetSpan(lines, 1, 6, 7),
            head(1, 6) + "  1 | a" + kTag + "b\n    |   ^\n");
}

// A byte that starts no code point reaches no continuation byte: it is one
// character, and so is the byte after it.
TEST(Snippet, AByteThatStartsNoCodePointIsOneCharacter) {
  const std::vector<std::string> lines = {"a" + kBadLead + "\x80" + "b"};
  // 'a', the bad lead and the stray byte: the caret is 3 characters in.
  EXPECT_EQ(snippetSpan(lines, 1, 4, 5),
            head(1, 4) + "  1 | a" + kBadLead + "\x80" + "b\n    |    ^\n");
}

// Continuation bytes at a line's start reach no lead byte at all: each is
// one character.
TEST(Snippet, ContinuationBytesAtTheStartAreOneCharacterEach) {
  const std::vector<std::string> lines = {rep(kStray, 4) + "b"};
  EXPECT_EQ(snippetSpan(lines, 1, 5, 6),
            head(1, 5) + "  1 | " + rep(kStray, 4) + "b\n    |     ^\n");
}

// A line of at most 120 characters is shown whole however many bytes it
// takes: the width is counted in characters, not in bytes.
TEST(Snippet, ALineShortInCharactersIsShownWholeHoweverManyBytes) {
  const std::vector<std::string> lines = {rep(kAcute, 100)}; // 200 bytes
  EXPECT_EQ(snippetSpan(lines, 1, 1, 3),
            head(1, 1) + "  1 | " + rep(kAcute, 100) + "\n    | ^\n");
}

// Near a long line's start the window begins with the line: there are no
// characters cut before it, so no ellipsis stands there.
TEST(Snippet, NearTheStartTheWindowBeginsWithTheLine) {
  const std::vector<std::string> lines = {rep("x", 200)};
  EXPECT_EQ(snippet(lines, 1, 11), head(1, 11) + "  1 | " + rep("x", 117) +
                                       "...\n    | " + std::string(10, ' ') +
                                       "^~\n");
}

// Near a long line's end the window ends with the line: the cut is before
// it, and the last characters are shown.
TEST(Snippet, NearTheEndTheWindowEndsWithTheLine) {
  const std::vector<std::string> lines = {rep("x", 200)};
  EXPECT_EQ(snippet(lines, 1, 196), head(1, 196) + "  1 | ..." + rep("x", 117) +
                                        "\n    | " + std::string(3 + 112, ' ') +
                                        "^~\n");
}

// The lines around the caret's line are shown beside its window: a line
// that fits is shown whole, and a long one from the window's first byte on.
TEST(Snippet, TheLinesAroundAreShownBesideTheWindow) {
  const std::vector<std::string> lines = {rep("a", 50), rep("x", 200),
                                          rep("c", 300)};
  EXPECT_EQ(snippet(lines, 2, 101),
            head(2, 101) + "  1 | " + rep("a", 50) + "\n" + "  2 | ..." +
                rep("x", 114) + "...\n" + "    | " + std::string(3 + 60, ' ') +
                "^~\n" + "  3 | ..." + rep("c", 114) + "...\n");
}

// A line that ends before the window's first byte shows its last
// characters instead.
TEST(Snippet, ALineEndingBeforeTheWindowShowsItsLastCharacters) {
  const std::vector<std::string> lines = {rep("x", 4000), rep("c", 200)};
  const std::string out = snippet(lines, 1, 2001);
  // The caret's line is windowed around the caret, far past where line 2
  // ends, so line 2 shows its own last 117 characters after a cut.
  EXPECT_NE(out.find("\n  2 | ..." + rep("c", 117) + "\n"), std::string::npos)
      << out.substr(0, 200);
}

// A location on a line the source does not have gets no snippet at all,
// rather than a read past the lines.
TEST(Snippet, ALineNumberPastTheSourceGetsNoSnippet) {
  const std::vector<std::string> lines = {"let a = 1;", "let b = 2;"};
  EXPECT_EQ(snippet(lines, 5, 3), head(5, 3));
}

// A column before the first (as a frontend plugin's AST may carry) stands
// at the line's start, and so does the first column.
TEST(Snippet, AColumnBeforeTheFirstStandsAtTheLineStart) {
  const std::vector<std::string> lines = {"abc"};
  EXPECT_EQ(snippetSpan(lines, 1, 0, 2), head(1, 0) + "  1 | abc\n    | ^\n");
  EXPECT_EQ(snippetSpan(lines, 1, 1, 3), head(1, 1) + "  1 | abc\n    | ^~\n");
}

// A caret inside the character a line begins with stands at the line's
// start, not one character in.
TEST(Snippet, ACaretInsideTheFirstCharacterStandsAtTheStart) {
  const std::vector<std::string> lines = {kAcute + "bc"};
  EXPECT_EQ(snippetSpan(lines, 1, 2, 3),
            head(1, 2) + "  1 | " + kAcute + "bc\n    | ^\n");
}

// The lines shown are the one before and the one after, not any further.
TEST(Snippet, OnlyTheLineBeforeAndTheLineAfterAreShown) {
  const std::vector<std::string> lines = {"one", "two", "three", "four"};
  EXPECT_EQ(snippet(lines, 2, 1), head(2, 1) + "  1 | one\n"
                                               "  2 | two\n"
                                               "    | ^~\n"
                                               "  3 | three\n");
}

// The underline covers the location's characters on the caret's line, so a
// location that ends on another line is marked by the caret alone.
TEST(Snippet, ALocationEndingOnAnotherLineHasNoUnderline) {
  const std::vector<std::string> lines = {"let a = 1;", "let b = 2;"};
  EXPECT_EQ(snippetSpan(lines, 1, 3, 7) /* ends on line 1 */,
            head(1, 3) + "  1 | let a = 1;\n    |   ^~~~\n"
                         "  2 | let b = 2;\n");
  std::ostringstream os;
  paykan::sema::DiagEngine diag(os);
  diag.setSourceInfo("f.ast", &lines);
  diag.error(paykan::ast::SourceLocation(1, 3, 2, 7),
             "use of undeclared variable 'zz'");
  EXPECT_EQ(os.str(), head(1, 3) + "  1 | let a = 1;\n    |   ^\n"
                                   "  2 | let b = 2;\n");
}

// Every character of the location is underlined, not every other one.
TEST(Snippet, TheUnderlineCoversEveryCharacterOfTheLocation) {
  const std::vector<std::string> lines = {"let abcdef = 1;"};
  EXPECT_EQ(snippetSpan(lines, 1, 5, 11),
            head(1, 5) + "  1 | let abcdef = 1;\n    |     ^~~~~~\n");
}

// A stray continuation byte after a three-byte character is its own
// character: the length the lead byte asks for decides where it ends.
TEST(Snippet, AStrayByteAfterAThreeByteCharacterIsOneCharacter) {
  const std::vector<std::string> lines = {"a" + kHiraA + kStray + "b"};
  EXPECT_EQ(snippetSpan(lines, 1, 5, 6),
            head(1, 5) + "  1 | a" + kHiraA + kStray + "b\n    |   ^\n");
}

// A caret in the middle of a long line is windowed around it, with the cut
// shown at both ends: the window does not jump to the line's last
// characters until the caret is near them.
TEST(Snippet, ACaretWellBeforeTheEndIsWindowedAroundIt) {
  const std::vector<std::string> lines = {rep("x", 300)};
  EXPECT_EQ(snippet(lines, 1, 201), head(1, 201) + "  1 | ..." + rep("x", 114) +
                                        "...\n    | " +
                                        std::string(3 + 60, ' ') + "^~\n");
}

// The window jumps to the line's last characters only once the caret is
// within a window's end of them: with a little more than that left, the
// cut still stands at both ends.
TEST(Snippet, TheWindowJumpsToTheEndOnlyNearIt) {
  const std::vector<std::string> lines = {rep("x", 300)};
  // 60 characters are left after the caret, more than the 57 that would
  // bring the line's end into the window.
  EXPECT_EQ(snippet(lines, 1, 241), head(1, 241) + "  1 | ..." + rep("x", 114) +
                                        "...\n    | " +
                                        std::string(3 + 60, ' ') + "^~\n");
}

// A long line beside the caret's line is shown from the window's column,
// moved on to a character's start so the snippet is whole UTF-8; where the
// line ends before the window would, it ends with the line.
TEST(Snippet, ALongNeighbourIsCutAtACharacterStart) {
  // Line 1 is 127 three-byte characters (381 bytes); the window of line 2
  // starts at byte 40, which is inside line 1's fourteenth character.
  const std::vector<std::string> lines = {rep(kHiraA, 127), rep("x", 200)};
  EXPECT_EQ(snippet(lines, 2, 101), head(2, 101) + "  1 | ..." +
                                        rep(kHiraA, 113) + "\n" + "  2 | ..." +
                                        rep("x", 114) + "...\n" + "    | " +
                                        std::string(3 + 60, ' ') + "^~\n");
}

// A line of exactly 120 characters is shown whole however many bytes it
// takes, wherever the caret stands in it.
TEST(Snippet, ALineOfExactlyTheWidthIsShownWhole) {
  const std::vector<std::string> lines = {rep(kAcute, 120)}; // 240 bytes
  EXPECT_EQ(snippetSpan(lines, 1, 201, 203), head(1, 201) + "  1 | " +
                                                 rep(kAcute, 120) + "\n    | " +
                                                 std::string(100, ' ') + "^\n");
}

// The caret stands after the line's last character, wherever the column
// is past it: the caret line is no longer than the line.
TEST(Snippet, ACaretPastItsLineStandsAfterIt) {
  const std::vector<std::string> lines = {"(paykan-ast 0.3.0",
                                          "  (unit @1:1-1:86922"};
  EXPECT_EQ(snippet(lines, 1, 86917),
            "f.ast:1:86917: error: use of undeclared variable 'zz'\n"
            "  1 | (paykan-ast 0.3.0\n"
            "    |                  ^\n"
            "  2 |   (unit @1:1-1:86922\n");
  // A long line's window ends with it, the caret after its last character.
  const std::vector<std::string> longLine = {std::string(300, 'x')};
  EXPECT_EQ(snippet(longLine, 1, 5000),
            "f.ast:1:5000: error: use of undeclared variable 'zz'\n"
            "  1 | ..." +
                std::string(117, 'x') + "\n    | " + std::string(120, ' ') +
                "^\n");
}

// The window counts characters, not bytes: a two-, three- or four-byte
// character counts as one and is never cut in half, so a snippet of a long
// line is whole UTF-8 and stays the same width whatever it is written in.
TEST(Snippet, AWindowOfMultiByteCharactersIsCutAtACharacter) {
  checkMultiByteWindow(kAcute);
  checkMultiByteWindow(kHiraA);
  checkMultiByteWindow(kGrin);
  checkMultiByteWindow(kTag);
}
