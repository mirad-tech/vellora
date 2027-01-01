#include <QtTest>
#include <optional>
#include <QSyntaxHighlighter>
#include <QTextDocument>
#include <QRegularExpression>
#include "code_highlight.h"
#include "theme.h"

// Expectations sampled from this project's installed legacy highlight.js
// TypeScript grammar and its actual hljs CSS, not generic token conventions.
class HighlightParity : public QObject {
  Q_OBJECT
  static QTextCharFormat token(const QString& text, const QString& word, const QString& language = "ts") {
    const int start = text.indexOf(QRegularExpression(QStringLiteral("\\b%1\\b").arg(QRegularExpression::escape(word))));
    for (const auto& range : codehighlight::ranges(text, language))
      if (range.start == start && range.length == word.size()) return range.format;
    return {};
  }
  // The format of the span covering exactly `piece` (its first occurrence), if any.
  static std::optional<QTextCharFormat> span(const QString& text, const QString& piece, const QString& language) {
    const int start = text.indexOf(piece);
    for (const auto& range : codehighlight::ranges(text, language))
      if (range.start == start && range.length == piece.size()) return range.format;
    return std::nullopt;
  }
  static bool isStrong(const std::optional<QTextCharFormat>& f) {
    return f && f->fontWeight() == int(QFont::DemiBold) && f->foreground().color() == theme::text();
  }
  static bool isMuted(const std::optional<QTextCharFormat>& f) {
    return f && f->fontWeight() != int(QFont::DemiBold) && !f->fontItalic() && f->foreground().color() == theme::muted();
  }
  static bool isComment(const std::optional<QTextCharFormat>& f) { return f && f->fontItalic(); }
 private slots:
  void fullFunctionFixtureTypesAndCalls() {
    const QString code = "type SearchResult = {\n  count: number;\n  activeIndex: number;\n};\n\n"
                         "const message = 'fixture text';\nconsole.log(message);";
    for (const QString word : {"type", "SearchResult", "const", "log"}) {
      const auto format = token(code, word);
      QCOMPARE(format.fontWeight(), int(QFont::DemiBold)); QCOMPARE(format.foreground().color(), theme::text());
    }
    for (const QString word : {"count", "activeIndex", "number", "console"}) {
      const auto format = token(code, word);
      QCOMPARE(format.fontWeight(), int(QFont::Normal)); QCOMPARE(format.foreground().color(), theme::muted());
    }
    QCOMPARE(token(code, "message").properties().size(), 0); // ordinary binding, not a function
  }
  void primitiveTypesAreMutedOnlyInTypescript_data() {
    QTest::addColumn<QString>("word");
    for (const QString word : {"any", "boolean", "never", "number", "string", "symbol", "unknown", "object", "bigint"})
      QTest::newRow(qPrintable(word)) << word;
  }
  void primitiveTypesAreMutedOnlyInTypescript() {
    QFETCH(QString, word);
    const auto format = token(word, word);
    QCOMPARE(format.fontWeight(), int(QFont::Normal)); QCOMPARE(format.foreground().color(), theme::muted());
    QVERIFY(codehighlight::ranges(word, "js").isEmpty());
  }
  void callsClassTitlesAndBuiltins() {
    const QString code = "function f(x: number) { return Math.max(x, 1); } foo(); obj.method(); setTimeout(f);";
    for (const QString word : {"f", "Math", "max", "foo", "method"})
      QCOMPARE(token(code, word).fontWeight(), int(QFont::DemiBold));
    QCOMPARE(token(code, "setTimeout").fontWeight(), int(QFont::Normal));
    QCOMPARE(token(code, "setTimeout").foreground().color(), theme::muted());
    QCOMPARE(token("void", "void", "ts").fontWeight(), int(QFont::Normal));
    QCOMPARE(token("void", "void", "js").fontWeight(), int(QFont::DemiBold));
  }
  void stringsCommentsAndUnknownLanguageRemainSafe() {
    const QString text = "// type Alias = number; call()\nconst value = 'type Fake = number; call()';";
    const auto ranges = codehighlight::ranges(text, "ts");
    QVERIFY(!ranges.isEmpty()); QVERIFY(ranges.first().format.fontItalic());
    for (const auto& range : ranges) {
      QVERIFY(range.start >= 0 && range.length > 0 && range.start + range.length <= text.size());
      if (text.mid(range.start, range.length).contains("call()"))
        QCOMPARE(range.format.fontWeight(), int(QFont::Normal));
    }
    QVERIFY(codehighlight::ranges(text, "cobol").isEmpty());
    QVERIFY(codehighlight::ranges(text, "text").isEmpty());
  }
  void moreLanguagesAndAliases() {
    for (const QString alias : {"c", "h", "cpp", "c++", "cc", "cxx", "hpp", "java", "go", "golang", "rust", "rs",
                                "python", "py", "Python", "language-cpp"})
      QVERIFY2(codehighlight::supports(alias), qPrintable(alias));
    QVERIFY(!codehighlight::supports("cobol"));
  }
  void cppTokens() {
    const QString code = QStringLiteral("#include <iostream>\n// say hi\nint main() {\n"
                                        "  std::string s = \"hi\"; auto raw = R\"x(a \"b\" )x\";\n"
                                        "  for (int i = 0; i < 1'000; ++i) std::cout << s;\n  return 0;\n}");
    QVERIFY(isMuted(span(code, "#include <iostream>", "cpp")));
    QVERIFY(isComment(span(code, "// say hi", "cpp")));
    QVERIFY(isMuted(span(code, "int", "cpp")));
    QVERIFY(isStrong(span(code, "main", "cpp")));
    QVERIFY(isStrong(span(code, "for", "cpp")));
    QVERIFY(isStrong(span(code, "return", "cpp")));
    QVERIFY(isMuted(span(code, "R\"x(a \"b\" )x\"", "cpp")));
    QVERIFY(isMuted(span(code, "1'000", "cpp")));
    QVERIFY(isMuted(span(code, "\"hi\"", "c++")));
    const int variable = code.indexOf("s = ");  // a plain variable stays plain
    for (const auto& range : codehighlight::ranges(code, "cpp")) QVERIFY(range.start + range.length <= variable || range.start > variable);
  }
  void pythonTokens() {
    const QString code = QStringLiteral("@app.route('/')\ndef handler(x):\n    \"\"\"Doc\n    line.\"\"\"\n"
                                        "    # note\n    return f\"{x}\" if x is not None else print(True)");
    QVERIFY(isMuted(span(code, "@app.route", "py")));
    QVERIFY(isStrong(span(code, "def", "py")));
    QVERIFY(isStrong(span(code, "handler", "py")));
    QVERIFY(isMuted(span(code, "\"\"\"Doc\n    line.\"\"\"", "python")));
    QVERIFY(isComment(span(code, "# note", "py")));
    QVERIFY(isMuted(span(code, "f\"{x}\"", "py")));
    QVERIFY(isMuted(span(code, "None", "py")));
    QVERIFY(isMuted(span(code, "print", "py")));
  }
  void rustTokens() {
    const QString code = QStringLiteral("/* outer /* inner */ still */\nfn first<'a>(s: &'a str) -> char {\n"
                                        "    let q = r#\"say \"hi\"\"#; println!(\"{}\", q); 'x'\n}");
    QVERIFY(isComment(span(code, "/* outer /* inner */ still */", "rust")));
    QVERIFY(isStrong(span(code, "fn", "rs")));
    QVERIFY(isStrong(span(code, "first", "rs")));
    QVERIFY(isMuted(span(code, "'a", "rs")));
    QVERIFY(isMuted(span(code, "str", "rs")));
    QVERIFY(isMuted(span(code, "r#\"say \"hi\"\"#", "rs")));
    QVERIFY(isMuted(span(code, "println!", "rs")));
    QVERIFY(isMuted(span(code, "'x'", "rs")));
  }
  void goAndJavaTokens() {
    const QString go = QStringLiteral("func main() {\n\tmsg := `raw\nline`\n\tif msg != nil { fmt.Println(len(msg)) }\n}");
    QVERIFY(isStrong(span(go, "func", "go")));
    QVERIFY(isMuted(span(go, "`raw\nline`", "go")));
    QVERIFY(isMuted(span(go, "nil", "go")));
    QVERIFY(isMuted(span(go, "len", "go")));
    QVERIFY(isStrong(span(go, "Println", "go")));
    const QString java = QStringLiteral("@Override\npublic class Greeter extends Base {\n  String greet() { return \"hi\"; }\n"
                                        "  String block = \"\"\"\n    line // not comment\n    \\\"ok\\\"\n    \"\"\";\n}");
    QVERIFY(isMuted(span(java, "@Override", "java")));
    QVERIFY(isStrong(span(java, "class", "java")));
    QVERIFY(isStrong(span(java, "Greeter", "java")));
    QVERIFY(isMuted(span(java, "String", "java")));
    QVERIFY(isStrong(span(java, "greet", "java")));
    QVERIFY(isMuted(span(java, "\"\"\"\n    line // not comment\n    \\\"ok\\\"\n    \"\"\"", "java")));
  }
  void programNumbersStopAtRangesAndCalls() {
    const QString rust = QStringLiteral("for i in 0..vec.len() { let s = 10.to_string(); let n = 10usize-1; let f = 1.5e-3; }");
    QVERIFY(isMuted(span(rust, "0", "rs")));  // not "0..vec.len"
    QVERIFY(isStrong(span(rust, "len", "rs")));
    QVERIFY(isMuted(span(rust, "10", "rs")));  // not "10.to_string"
    QVERIFY(isStrong(span(rust, "to_string", "rs")));
    QVERIFY(isMuted(span(rust, "10usize", "rs")));  // not "10usize-1"
    QVERIFY(isMuted(span(rust, "1.5e-3", "rs")));
    QVERIFY(isMuted(span(QStringLiteral("int n = 0x1p+3;"), "0x1p+3", "java")));
  }
  void cppPreprocessorCommentsAndContinuations() {
    const QString code = QStringLiteral("#include \"a.h\" // c\n#define P \"/*\"\nint x;\n#define X(a) \\\r\n  (a)\r\nreturn$x;");
    QVERIFY(isMuted(span(code, "#include \"a.h\" ", "cpp")));
    QVERIFY(isComment(span(code, "// c", "cpp")));
    QVERIFY(isMuted(span(code, "#define P \"/*\"", "cpp")));
    QVERIFY(isMuted(span(code, "int", "cpp")));  // not swallowed by the "/*" in the string
    QVERIFY(isMuted(span(code, "#define X(a) \\\r\n  (a)", "cpp")));  // CRLF continuation
    QVERIFY(isStrong(span(code, "return", "cpp")));  // '$' ends the word
  }
  void cppUnclosedStringStopsAtLineEnd() {
    const QString code = QStringLiteral("const char* s = \"open\nint main() { return 0; }");
    QVERIFY(isMuted(span(code, "\"open", "cpp")));
    QVERIFY(isStrong(span(code, "main", "cpp")));
    QVERIFY(isStrong(span(code, "return", "c")));
  }
  void declarationNameResetsAtPunctuation() {
    const QString cpp = QStringLiteral("enum { Foo, Bar };\nnamespace { MyType y; }\ntemplate<class> Status f();");
    QVERIFY(isStrong(span(cpp, "enum", "cpp")));
    QVERIFY(!span(cpp, "Foo", "cpp"));
    QVERIFY(!span(cpp, "MyType", "cpp"));
    QVERIFY(!span(cpp, "Status", "cpp"));
    QVERIFY(isStrong(span(cpp, "f", "cpp")));
    const QString rust = QStringLiteral("let f: fn(arg: i32) = g;");
    QVERIFY(!span(rust, "arg", "rs"));
  }
  void pythonDecoratorOnlyAtLineStart() {
    const QString code = QStringLiteral("C = A@B\n  @dec\ndef f(): pass");
    QVERIFY(!span(code, "@B", "py"));
    QVERIFY(isMuted(span(code, "@dec", "py")));
  }
  void newLexersStayInBounds() {
    const QList<QPair<QString, QString>> samples = {
        {"cpp", QStringLiteral("#define X(a) \\\n  (a)\nauto s = u8R\"d(x)d\"; char c = '\\n'; /* open")},
        {"python", QStringLiteral("s = '''never closed\nx = rb'\\x00' # c")},
        {"rust", QStringLiteral("let c = '\\u{1F600}'; let e = '\U0001F600'; br##\"x\"##; /* /* open")},
        {"go", QStringLiteral("s := `open")},
        {"java", QStringLiteral("char c = '\\''; int n = 0x1p+3; @")},
        {"c", QStringLiteral("0x1e+2 1.5e-3f 'a")}};
    for (const auto& sample : samples) {
      QVERIFY(!codehighlight::ranges(sample.second, sample.first).isEmpty());
      for (int length = 0; length <= sample.second.size(); ++length) {
        int previousEnd = 0;
        for (const auto& range : codehighlight::ranges(sample.second.left(length), sample.first)) {
          QVERIFY(range.start >= previousEnd);
          QVERIFY(range.length > 0);
          QVERIFY(range.start + range.length <= length);
          previousEnd = range.start + range.length;
        }
      }
    }
  }
  // Unmatched emphasis, link and code delimiters on one long line used to
  // rescan to the end of the text for every character (quadratic).
  void markdownLongUnmatchedLinesStayLinear() {
    const QList<QString> inputs = {QString(100000, QLatin1Char('[')), QStringLiteral("/*").repeated(100000),
                                   QStringLiteral("a*").repeated(100000), QStringLiteral("``a`").repeated(50000),
                                   QStringLiteral("[x]").repeated(60000)};
    for (const QString& input : inputs) {
      QElapsedTimer timer;
      timer.start();
      const auto ranges = codehighlight::ranges(input, QStringLiteral("md"));
      QVERIFY2(timer.elapsed() < 1500, qPrintable(QStringLiteral("%1 chars of %2: %3 ms")
                                                      .arg(input.size()).arg(input.left(4)).arg(timer.elapsed())));
      for (const auto& range : ranges) QVERIFY(range.start >= 0 && range.start + range.length <= input.size());
    }
    // Still matched within a line, and never across one.
    QVERIFY(span(QStringLiteral("a *em* b"), QStringLiteral("*em*"), "md"));
    QVERIFY(span(QStringLiteral("__strong__ [l](u) ![i](p)"), QStringLiteral("__strong__"), "md"));
    QVERIFY(isMuted(span(QStringLiteral("__strong__ [l](u) ![i](p)"), QStringLiteral("[l](u)"), "md")));
    QVERIFY(isMuted(span(QStringLiteral("__strong__ [l](u) ![i](p)"), QStringLiteral("![i](p)"), "md")));
    QVERIFY(!span(QStringLiteral("a *no\nspan* b"), QStringLiteral("*no\nspan*"), "md"));
    QVERIFY(!span(QStringLiteral("[no\n](x)"), QStringLiteral("[no\n](x)"), "md"));
    QVERIFY(span(QStringLiteral("x `code\nspan` y"), QStringLiteral("`code\nspan`"), "md"));
  }
  void displayFormattingDoesNotEditDocument() {
    class DisplayHighlighter : public QSyntaxHighlighter {
     public: using QSyntaxHighlighter::QSyntaxHighlighter;
      void highlightBlock(const QString& text) override {
        for (const auto& range : codehighlight::ranges(text, "ts")) setFormat(range.start, range.length, range.format);
      }
    };
    const QString original = "type SearchResult = { count: number; };\nconsole.log('unchanged');";
    QTextDocument document(original);
    document.clearUndoRedoStacks(); // Exclude the constructor's initial text insertion.
    document.setModified(false);
    QVERIFY(!document.isUndoAvailable());
    DisplayHighlighter highlighter(&document); highlighter.rehighlight();
    QCOMPARE(document.toPlainText(), original); QVERIFY(!document.isModified()); QVERIFY(!document.isUndoAvailable());
  }
};
QTEST_MAIN(HighlightParity)
#include "highlight_parity.moc"
