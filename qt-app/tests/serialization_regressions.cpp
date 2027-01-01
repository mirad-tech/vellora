#include <QtWidgets>
#include <QtTest>
#include <QCryptographicHash>
#include <QPainter>
#include <QImage>
#include "bridge.h"
#include "document_view.h"
#include "image_transfer.h"
#include "math_render.h"
#include "test_helpers.h"

class SerializationRegressions : public QObject {
  Q_OBJECT
  static QString save(const QString& original, const DocumentView& view) { return test_helpers::spliceDraft(view, original); }
  static void load(DocumentView& view, const QString& original) { test_helpers::loadDocument(view, original); }
  static void insert(DocumentView& view, const QString& text) { test_helpers::commitIme(&view, text, 0, 0, true); }
  static QString paragraphText(const QJsonObject& node) {
    QString text;
    for (const auto& run : node.value("runs").toArray()) text += run.toObject().value("text").toString();
    return text;
  }
 private slots:
  // First in the suite, so this is the process's first Cyrillic formula:
  // MicroTeX used to try loading a Cyrillic XML alphabet (never shipped) on
  // the first Cyrillic letter it met, and that first formula came out ~4 px wide.
  void firstCyrillicTextFormulaHasItsFullWidth() {
    const auto first = math_render::measure(QStringLiteral("\\text{привет}"), false, 20);
    QVERIFY2(first.ok, qPrintable(first.error));
    const auto again = math_render::measure(QStringLiteral("\\text{привет} "), false, 20);
    const auto bare = math_render::measure(QStringLiteral("привет"), false, 20);
    const auto latin = math_render::measure(QStringLiteral("\\text{privet}"), false, 20);
    QVERIFY2(first.width > latin.width / 2, qPrintable(QString::number(first.width)));
    QCOMPARE(first.width, again.width);
    QCOMPARE(first.width, bare.width);
  }

  void paragraphPrefixes_data() {
    QTest::addColumn<QString>("text");
    QTest::newRow("four-spaces") << QString("    indented text");
    QTest::newRow("tab") << QString("\tindented text");
    QTest::newRow("mixed-indent") << QString(" \t  indented text");
    QTest::newRow("ordered") << QString("1. literal list");
    QTest::newRow("ordered-paren") << QString("9) literal list");
    QTest::newRow("rule") << QString("---");
    QTest::newRow("heading") << QString("# literal heading");
    QTest::newRow("quote") << QString("> literal quote");
    QTest::newRow("table-marker") << QString("| A | B |");
    QTest::newRow("three-space-list") << QString("   1. literal list");
  }
  void paragraphPrefixes() {
    QFETCH(QString, text);
    const QString original = QStringLiteral("seed\n\nTail\n");
    DocumentView view; load(view, original); QVERIFY(view.revealText("seed")); insert(view, text);
    const QString saved = save(original, view); QVERIFY(!saved.isEmpty());
    const auto blocks = bridge::planFor(saved).value("plan").toObject().value("blocks").toArray();
    QCOMPARE(blocks.size(), 2);
    QCOMPARE(blocks.first().toObject().value("type").toString(), QString("paragraph"));
    QCOMPARE(paragraphText(blocks.first().toObject()), text);
    QVERIFY(saved.endsWith("\n\nTail\n"));
    QTest::keyClick(&view, Qt::Key_Z, Qt::ControlModifier); QCOMPARE(save(original, view), original);
  }
  void structuralSplitPrefixes_data() { paragraphPrefixes_data(); }
  void structuralSplitPrefixes() {
    QFETCH(QString, text);
    const QString original = QStringLiteral("prefixsuffix\n\nTail\n");
    DocumentView view; load(view, original); QVERIFY(view.revealText("prefix"));
    QTest::keyClick(&view, Qt::Key_Right); QTest::keyClick(&view, Qt::Key_Return);
    QVERIFY(view.revealText("suffix")); insert(view, text);
    const QString saved = save(original, view); QVERIFY(!saved.isEmpty());
    const auto blocks = bridge::planFor(saved).value("plan").toObject().value("blocks").toArray();
    QCOMPARE(blocks.size(), 3);
    QCOMPARE(blocks.at(1).toObject().value("type").toString(), QString("paragraph"));
    QCOMPARE(paragraphText(blocks.at(1).toObject()), text);
    QVERIFY(saved.endsWith("\n\nTail\n"));
    QTest::keyClick(&view, Qt::Key_Z, Qt::ControlModifier);
    QTest::keyClick(&view, Qt::Key_Z, Qt::ControlModifier); QCOMPARE(save(original, view), original);
  }
  void multilineHardBreakCannotBecomeTable() {
    const QString original = QStringLiteral("seed\n\nTail\n");
    DocumentView view; load(view, original); QVERIFY(view.revealText("seed")); insert(view, "| A | B |");
    QTest::keyClick(&view, Qt::Key_Return, Qt::ControlModifier); insert(view, ":--- | ---:");
    const QString saved = save(original, view);
    const auto blocks = bridge::planFor(saved).value("plan").toObject().value("blocks").toArray();
    QCOMPARE(blocks.size(), 2); QCOMPARE(blocks.first().toObject().value("type").toString(), QString("paragraph"));
    QVERIFY(saved.contains("\\| A | B |  \n\\:--- | ---:"));
    DocumentView reopened; load(reopened, saved);
    QVERIFY(reopened.document()->toPlainText().contains("| A | B |\n:--- | ---:"));
  }
  // Editing a block keeps how its source wrote hard breaks and no-break
  // spaces: a `\` hard break does not become trailing spaces (which trimming
  // tools remove), and `&nbsp;` does not become a literal character.
  void editedBlockKeepsBreakAndNoBreakSpaceSpelling_data() {
    QTest::addColumn<QString>("original");
    QTest::addColumn<QString>("expected");
    QTest::newRow("backslash") << QString("back\\\nnext line\n\nTail\n") << QString("back\\\nnext lineX\n\nTail\n");
    QTest::newRow("spaces") << QString("back  \nnext line\n\nTail\n") << QString("back  \nnext lineX\n\nTail\n");
    QTest::newRow("bold") << QString("**bold**\\\nnext line\n\nTail\n") << QString("**bold**\\\nnext lineX\n\nTail\n");
    QTest::newRow("entity") << QString("A&nbsp;B next line\n\nTail\n") << QString("A&nbsp;B next lineX\n\nTail\n");
    QTest::newRow("literal") << QString::fromUtf8("A\u00A0B next line\n\nTail\n")
                             << QString::fromUtf8("A\u00A0B next lineX\n\nTail\n");
  }
  void editedBlockKeepsBreakAndNoBreakSpaceSpelling() {
    QFETCH(QString, original);
    QFETCH(QString, expected);
    DocumentView view; load(view, original); QVERIFY(view.revealText("next line"));
    QTest::keyClick(&view, Qt::Key_Right); insert(view, "X");
    QCOMPARE(save(original, view), expected);
  }
  void newHardBreakFollowsTheBlocksBackslashes() {
    const QString original = QStringLiteral("a\\\nb\n\nTail\n");
    DocumentView view; load(view, original); QVERIFY(view.revealText("b"));
    QTest::keyClick(&view, Qt::Key_Right); QTest::keyClick(&view, Qt::Key_Return, Qt::ControlModifier);
    insert(view, "c");
    QCOMPARE(save(original, view), QStringLiteral("a\\\nb\\\nc\n\nTail\n"));
    // A break at the end of the block stays two spaces: a `\` there is text.
    QTest::keyClick(&view, Qt::Key_Return, Qt::ControlModifier);
    const QString ended = save(original, view);
    QVERIFY2(!ended.contains("c\\"), qPrintable(ended));
  }
  void indentedOrderedItemStartsItsOwnListAtOne() {
    const QString original = QStringLiteral("1. a\n2. b\n3. c\n4. d\n");
    DocumentView view; load(view, original); QVERIFY(view.revealText("c"));
    QTest::keyClick(&view, Qt::Key_Tab);
    QVERIFY2(view.document()->toPlainText().contains("1. a\n2. b\n1. c\n3. d"), qPrintable(view.document()->toPlainText()));
    QCOMPARE(save(original, view), QStringLiteral("1. a\n2. b\n   1. c\n3. d\n"));
    // A second indented item continues the nested list.
    QVERIFY(view.revealText("d")); QTest::keyClick(&view, Qt::Key_Tab);
    QCOMPARE(save(original, view), QStringLiteral("1. a\n2. b\n   1. c\n   2. d\n"));
    // Moving both back out restores the original numbering.
    QTest::keyClick(&view, Qt::Key_Tab, Qt::ShiftModifier);
    QVERIFY(view.revealText("c")); QTest::keyClick(&view, Qt::Key_Tab, Qt::ShiftModifier);
    QCOMPARE(save(original, view), original);
  }
  void orderedListRenumbersWhileEditing() {
    const QString original = QStringLiteral("1. first\n2. second\n3. third\n\nTail\n");
    DocumentView view; load(view, original); QVERIFY(view.revealText("first"));
    QTest::keyClick(&view, Qt::Key_Right); QTest::keyClick(&view, Qt::Key_Return); insert(view, "n");
    QVERIFY(view.document()->toPlainText().contains("1. first\n2. n\n3. second\n4. third"));
    // Backspace after the only letter removes the letter, not the marker.
    QTest::keyClick(&view, Qt::Key_Backspace);
    QVERIFY(view.document()->toPlainText().contains("1. first\n2. \n3. second\n4. third"));
    // Backspace on the marker of the emptied item between two items takes the
    // item away, caret back at the end of the item above (no empty line left).
    QTest::keyClick(&view, Qt::Key_Backspace);
    QVERIFY(view.document()->toPlainText().contains("1. first\n2. second\n3. third"));
    insert(view, "Z");
    QVERIFY(view.document()->toPlainText().contains("1. firstZ\n2. second\n3. third"));
    QTest::keyClick(&view, Qt::Key_Backspace);
    QCOMPARE(save(original, view), original);
  }
  void tableColumnAlignmentIsShown() {
    const QString original = QStringLiteral("| L | C | R |\n|:--|:-:|--:|\n| a | b | c |\n");
    DocumentView view; load(view, original);
    QHash<QString, Qt::Alignment> seen;
    for (QTextBlock block = view.document()->begin(); block.isValid(); block = block.next())
      seen.insert(block.text(), block.blockFormat().alignment() & Qt::AlignHorizontal_Mask);
    QCOMPARE(seen.value("b"), Qt::Alignment(Qt::AlignHCenter));
    QCOMPARE(seen.value("c"), Qt::Alignment(Qt::AlignRight));
    QCOMPARE(seen.value("R"), Qt::Alignment(Qt::AlignRight));
    QVERIFY(!(seen.value("a") & (Qt::AlignRight | Qt::AlignHCenter)));
  }

  // ---- Math ($...$, $$...$$) ----
  static int mathPosition(const DocumentView& view, int nth = 0) {
    const QString text = view.document()->toPlainText();
    int found = -1;
    for (int i = 0; i <= nth; ++i) { found = text.indexOf(QChar::ObjectReplacementCharacter, found + 1); if (found < 0) return -1; }
    return found;
  }
  void mathRoundTripsUntouchedAndEdited() {
    const QString original = QStringLiteral("质能 $E = mc^2$ 与 $\\frac{1}{2}$ 结尾\n\n$$\n\\int_0^1 x\\,dx\n$$\n\nTail\n");
    DocumentView view; load(view, original);
    const auto blocks = test_helpers::planBlocks(original);
    QCOMPARE(blocks.size(), 3);
    QCOMPARE(mathPosition(view, 2) >= 0, true);
    // An edit beside a formula keeps every formula's authored spelling.
    QVERIFY(view.revealText("结尾")); insert(view, "!");
    QCOMPARE(save(original, view), QStringLiteral("质能 $E = mc^2$ 与 $\\frac{1}{2}$ !\n\n$$\n\\int_0^1 x\\,dx\n$$\n\nTail\n"));
    QTest::keyClick(&view, Qt::Key_Z, Qt::ControlModifier); QCOMPARE(save(original, view), original);
    // Editing a formula writes the new TeX; undo restores the source.
    QVERIFY(view.editMathAt(mathPosition(view, 0)));
    QVERIFY(view.mathEditorOpen());
    view.setMathEditorText(QStringLiteral("E=mc^3"));
    view.commitMathEditor(true);
    QVERIFY(!view.mathEditorOpen());
    QCOMPARE(save(original, view), QStringLiteral("质能 $E=mc^3$ 与 $\\frac{1}{2}$ 结尾\n\n$$\n\\int_0^1 x\\,dx\n$$\n\nTail\n"));
    QTest::keyClick(&view, Qt::Key_Z, Qt::ControlModifier); QCOMPARE(save(original, view), original);
    // The display formula keeps its own lines when edited.
    QVERIFY(view.editMathAt(mathPosition(view, 2)));
    view.setMathEditorText(QStringLiteral("a\n- b"));
    view.commitMathEditor(true);
    QCOMPARE(save(original, view), QStringLiteral("质能 $E = mc^2$ 与 $\\frac{1}{2}$ 结尾\n\n$$\na\n- b\n$$\n\nTail\n"));
    // Escape cancels; an emptied formula is removed.
    QVERIFY(view.editMathAt(mathPosition(view, 0)));
    view.setMathEditorText(QStringLiteral("zzz"));
    view.commitMathEditor(false);
    QVERIFY(!save(original, view).contains("zzz"));
    QVERIFY(view.editMathAt(mathPosition(view, 1)));
    view.setMathEditorText(QString());
    view.commitMathEditor(true);
    QVERIFY(save(original, view).startsWith(QStringLiteral("质能 $E = mc^2$ 与  结尾")));
  }
  void dollarsAreEscapedOnlyWhenTheyWouldPair() {
    const QString original = QStringLiteral("seed\n\nTail\n");
    {
      DocumentView view; load(view, original); QVERIFY(view.revealText("seed")); insert(view, "$5 与 $10");
      QVERIFY2(save(original, view).startsWith("$5 与 $10"), qPrintable(save(original, view)));
    }
    {
      DocumentView view; load(view, original); QVERIFY(view.revealText("seed")); insert(view, "a$b$c");
      const QString saved = save(original, view);
      QVERIFY2(saved.startsWith("a\\$b\\$c"), qPrintable(saved));
      QCOMPARE(paragraphText(test_helpers::planBlocks(saved).first().toObject()), QStringLiteral("a$b$c"));
    }
  }
  void insertMathCommandMakesInlineAndDisplayFormulas() {
    const QString original = QStringLiteral("x + y\n\nTail\n");
    DocumentView view; load(view, original);
    // A selection becomes an inline formula.
    QVERIFY(view.revealText("x + y"));
    QVERIFY(view.insertMath());
    QVERIFY(!view.mathEditorOpen());
    QCOMPARE(save(original, view), QStringLiteral("$x + y$\n\nTail\n"));
    // An empty paragraph gets a display formula and its editor.
    QVERIFY(view.revealText("Tail"));
    QTest::keyClick(&view, Qt::Key_Home);
    QTest::keyClick(&view, Qt::Key_Return);
    QTest::keyClick(&view, Qt::Key_Up);
    QVERIFY(view.insertMath());
    QVERIFY(view.mathEditorOpen());
    view.setMathEditorText(QStringLiteral("\\sqrt{2}"));
    view.commitMathEditor(true);
    const QString saved = save(original, view);
    QVERIFY2(saved.contains(QStringLiteral("\n\n$$\n\\sqrt{2}\n$$\n\nTail\n")), qPrintable(saved));
    // Inserting and cancelling leaves nothing behind.
    QVERIFY(view.revealText("Tail")); QTest::keyClick(&view, Qt::Key_End);
    QVERIFY(view.insertMath());
    view.commitMathEditor(false);
    QCOMPARE(save(original, view), saved);
  }
  void mathInTableCellsEscapesPipes() {
    const QString original = QStringLiteral("| a | b |\n|---|---|\n| $\\lvert x \\rvert$ | $y$ |\n");
    DocumentView view; load(view, original);
    QVERIFY(view.editMathAt(mathPosition(view, 1)));
    view.setMathEditorText(QStringLiteral("|y|"));
    view.commitMathEditor(true);
    const QString saved = save(original, view);
    QVERIFY2(saved.contains(QStringLiteral("$\\|y\\|$")), qPrintable(saved));
    QVERIFY2(saved.contains(QStringLiteral("$\\lvert x \\rvert$")), qPrintable(saved));
    const auto blocks = test_helpers::planBlocks(saved);
    QCOMPARE(blocks.first().toObject().value("type").toString(), QStringLiteral("table"));
  }
  void mathRenderHandlesTagColorBoldAndCancel() {
    const QString matrix = R"(\begin{pmatrix}a&b\\c&d\end{pmatrix})";
    const QString colored = "\\color{red}" + matrix;
    QCOMPARE(math_render::normalized(colored), "\\textcolor{red}{" + matrix + "}");
    const auto size = math_render::measure(colored, true, 30);
    QVERIFY(size.ok && size.width > 30);
    QCOMPARE(size.width, math_render::measure(matrix, true, 30).width);
    // `\color` as a switch colors the rest of its group, cell or line.
    QCOMPARE(math_render::normalized(QStringLiteral("{\\color{red} x + y} = z")),
             QStringLiteral("{\\textcolor{red}{ x + y}} = z"));
    QCOMPARE(math_render::normalized(QStringLiteral("\\color{red} 1 & 2 \\\\ 3")),
             QStringLiteral("\\textcolor{red}{ 1 }& 2 \\\\ 3"));
    QCOMPARE(math_render::normalized(QStringLiteral(">{\\color{red}}c")), QStringLiteral(">{\\color{red}}c"));
    QCOMPARE(math_render::normalized(QStringLiteral("\\colorbox{red}{x}")), QStringLiteral("\\colorbox{red}{x}"));
    // A tag is drawn apart from the body; the body measures the same.
    const auto plain = math_render::measure(QStringLiteral("E = mc^2"), true, 20);
    const auto tagged = math_render::measure(QStringLiteral("E = mc^2 \\tag{1}"), true, 20);
    QVERIFY(plain.ok && tagged.ok);
    QCOMPARE(plain.tagWidth, 0.0);
    QVERIFY(tagged.tagWidth > 0);
    QCOMPARE(tagged.width, plain.width);
    QVERIFY(math_render::fullWidth(tagged) > tagged.width + tagged.tagWidth);
    const auto starred = math_render::measure(QStringLiteral("x \\tag*{A}"), true, 20);
    QVERIFY(starred.ok && starred.tagWidth > 0 && starred.tagWidth < tagged.tagWidth * 2);
    QCOMPARE(math_render::measure(QStringLiteral("a \\notag"), true, 20).width,
             math_render::measure(QStringLiteral("a"), true, 20).width);
    // `\pmb` and `\cancel` are commands, not unknown text (which renders wide).
    QCOMPARE(math_render::measure(QStringLiteral("\\pmb{x}"), false, 20).width,
             math_render::measure(QStringLiteral("\\boldsymbol{x}"), false, 20).width);
    QCOMPARE(math_render::measure(QStringLiteral("\\cancel{x}"), false, 20).width,
             math_render::measure(QStringLiteral("x"), false, 20).width);
    // The Markdown is untouched.
    const QString original = QStringLiteral("$$\n\\color{red} E = mc^2 \\tag{1}\n$$\n");
    DocumentView view; load(view, original);
    QCOMPARE(save(original, view), original);
  }
  void mathRenderTranslatesChemistry() {
    const auto ce = [](const char* tex) { return math_render::normalized(QString::fromUtf8(tex)); };
    QCOMPARE(ce("\\ce{H2O}"), QStringLiteral("{{\\mathrm{H}_{2}\\mathrm{O}}}"));
    QCOMPARE(ce("\\ce{SO4^2-}"), QStringLiteral("{{\\mathrm{S}\\mathrm{O}_{4}^{2{-}}}}"));
    QCOMPARE(ce("\\ce{NH4+}"), QStringLiteral("{{\\mathrm{N}\\mathrm{H}_{4}^{+}}}"));
    QCOMPARE(ce("\\ce{2H2 + O2 -> 2H2O}"),
             QStringLiteral("{{2\\,\\mathrm{H}_{2}} + {\\mathrm{O}_{2}} \\mathrel{\\longrightarrow} {2\\,\\mathrm{H}_{2}\\mathrm{O}}}"));
    QCOMPARE(ce("\\ce{^{14}_{6}C}"), QStringLiteral("{{{}^{14}_{6}\\mathrm{C}}}"));
    QCOMPARE(ce("\\ce{CaCO3 ->[\\Delta] CaO + CO2 ^}"),
             QStringLiteral("{{\\mathrm{Ca}\\mathrm{C}\\mathrm{O}_{3}} \\mathrel{\\xrightarrow{{\\Delta}}} {\\mathrm{Ca}\\mathrm{O}} + "
                            "{\\mathrm{C}\\mathrm{O}_{2}} \\uparrow}"));
    QVERIFY(ce("\\ce{N2 + 3H2 <=>[高温][催化剂] 2NH3}").contains(QStringLiteral("\\text{高温}")));
    QCOMPARE(ce("\\pu{123 kJ/mol}"), QStringLiteral("{123\\,\\mathrm{kJ/mol}}"));
    for (const char* tex : {"\\ce{CuSO4*5H2O}", "\\ce{Ag+ (aq) + Cl- -> AgCl v}", "\\ce{CH3-CH=CH2}", "\\ce{HC#CH}",
                            "\\ce{Ca(OH)2}", "\\ce{N2 + 3H2 <=>[高温][催化剂] 2NH3}", "\\pu{9.8 m/s^2}", "\\ce{}"}) {
      const auto metrics = math_render::measure(QString::fromUtf8(tex), true, 20);
      QVERIFY2(metrics.ok, tex);
    }
  }
  void mathRenderRewritesCommandsMicroTexLacks() {
    const auto n = [](const char* tex) { return math_render::normalized(QString::fromUtf8(tex)); };
    QCOMPARE(n("\\bm x"), QStringLiteral("\\boldsymbol x"));
    QCOMPARE(n("a\\coloneqq b"), QStringLiteral("a\\mathrel{:=} b"));
    QCOMPARE(n("\\xRightarrow[b]{a}"), QStringLiteral("\\mathrel{\\underset{b}{\\overset{a}{\\Longrightarrow}}}"));
    QCOMPARE(n("\\begin{align*}a&=b\\end{align*}"), QStringLiteral("\\begin{align}a&=b\\end{align}"));
    QCOMPARE(n("\\begin{pmatrix*}[r]a\\end{pmatrix*}"), QStringLiteral("\\begin{pmatrix}a\\end{pmatrix}"));
    QCOMPARE(n("\\cancelto{0}{x}"), QStringLiteral("{\\cancel{x}}^{0}"));
    QCOMPARE(n("\\braket{x|y}"), QStringLiteral("\\left\\langle x|y\\right\\rangle "));
    QCOMPARE(n("a\\mkern18mu b"), QStringLiteral("a\\hspace{1em} b"));
    QCOMPARE(n("\\verb|x^2|"), QStringLiteral("\\texttt{x^2}"));
    QCOMPARE(n("\\pu{10 \\mu m}"), QStringLiteral("{10\\,\\mathrm{\\mu\\,m}}"));
    for (const char* tex : {"\\oiint_S \\vec E\\cdot d\\vec A", "\\oiiint_V", "A\\dashrightarrow B\\dashleftarrow C"})
      QVERIFY2(math_render::measure(QString::fromUtf8(tex), true, 20).ok, tex);
    // Unclosed groups and environments never reach the renderer.
    QVERIFY(n("\\mathbb{ ").isEmpty());
    QVERIFY(n("\\begin{matrix}a").isEmpty());
    QVERIFY(!n("\\{a\\}").isEmpty());
    QVERIFY(!n("a\\\\\\begin{matrix}b\\end{matrix}").isEmpty());
  }

  void mathRenderSurvivesMalformedInput() {
    // Inputs that crashed the renderer, then random fragments of the kind a
    // formula passes through while being typed. None may crash.
    QStringList inputs{QStringLiteral("\\limits"), QStringLiteral("\\nolimits"), QStringLiteral("\\kern"),
                       QStringLiteral("\\mathbb{ "), QStringLiteral("\\multicolumn{2}{c}{a}"),
                       QStringLiteral("\\scriptstyle\\over"), QStringLiteral("\\displaystyle\\choose"),
                       QStringLiteral("\\Bigg\\int"), QStringLiteral("\\genfrac\\sum{}{}{}{a}{b}"),
                       QStringLiteral("\\begin{aligned}\\scriptstyle"), QStringLiteral("\\left( x"),
                       QStringLiteral("\\ddot\\hline''"), QStringLiteral("\\mathop{\\choose}"),
                       QStringLiteral("x\\above"), QStringLiteral("\\b\\hdotsfor{}\\]"),
                       QStringLiteral("\\cr\\pu{\\beed}{}"),
                       QStringLiteral("\\displaystyle a\\over\\color{red}")};
    // Commands whose argument yields no atom at all.
    for (const char* tex : {"\\mathclap{@}", "\\shoveleft$", "\\shoveright$", "\\scalebox{2}{@}",
                            "\\raisebox{1em}{@}", "\\rotatebox{90}{@}", "\\resizebox{1em}{!}{@}",
                            "\\prescript{1}{2}{@}", "\\mathbb&", "\\smash&",
                            "\\substack\\multirow{2}{*}\\prescript",
                            "\\substack\\multicolumn{2}{c}$",
                            // \multirow naming more rows than the array has.
                            "\\begin{array}{c}\\multirow{5}{*}{a}\\end{array}",
                            "\\begin{matrix}\\multirow{-5}{*}{a}\\end{matrix}",
                            "\\substack{\\multirow{2}{*}{a}}",
                            // A braced group inside an array is not itself an array.
                            "\\\\{x\\\\y}\\hline", "\\\\{\\sqrt}\\hline",
                            "\\begin{matrix}{a&b}\\end{matrix}"})
      inputs << QString::fromLatin1(tex);
    static const char* pool[] = {"\\kern ", " \\kern  ", "\\kern x", "\\hskip", "\\mkern", "\\limits", "\\nolimits", "' ", "''", "^", "_", "{", "}", "&", "\\\\", "\\left(", "\\right)", "\\middle", "", "\\frac", "\\sqrt", "[", "]", "\\over", "\\atop", "\\choose", "\\begin{matrix}", "\\end{matrix}", "\\begin{array}{c}", "\\end{array}", "\\begin{cases}", "\\end{cases}", "\\begin{aligned}", "\\end{aligned}", "x", "y", "2", "\\sum", "\\int", "\\text{", "\\mathrm{", "\\color{red}", "\\textcolor{red}{", "\\hat", "\\overbrace", "\\underbrace", "\\boxed{", "\\not", "\\big", "\\left.", "\\right.", "\\cancel{", "\\substack{", "\\overset{", "\\stackrel{", "\\xrightarrow", "\\xrightarrow[", "\\operatorname{", "\\mathop{", "\\binom{", "\\cfrac{", "\\rule{", "\\raisebox{", "\\char", "\\char\"", "\\hline", "\\phantom{", "\\sideset{", "\\prescript{", "\\tag{", "\\nonumber", "\\\\[2pt]", "\\displaystyle", "\\scriptstyle", "\\mathbb{", "\\mathcal{", "\\pmb{", "\\boldsymbol{", "\\dot", "\\ddot", "\\vec", "\\widehat{", "~", "#", "%", " ", " ", "\\,", "\\!", "\\quad", "\\dots", "\\cdots", "\\verb", "\\fbox{", "\\colorbox{red}{", "\\fcolorbox{red}{blue}{", "\\hspace{", "\\vspace{", "\\includegraphics{", "\\label{", "\\ref{", "\\newline", "\\cr", "\\multicolumn{2}{c}{", "\\cline{1-2}", "\\genfrac", "\\dfrac", "\\tfrac", "\\lim", "\\max", "\\to", "\\mapsto", "\\{", "\\}", "\\langle", "\\rangle", "\\", ""};
    quint32 state = 7;
    const auto next = [&state]() {
      state ^= state << 13;
      state ^= state >> 17;
      state ^= state << 5;
      return state;
    };
    for (int n = 0; n < 3000; ++n) {
      QString tex;
      const int parts = 1 + int(next() % 8);
      for (int k = 0; k < parts; ++k) tex += QString::fromUtf8(pool[next() % (sizeof pool / sizeof *pool)]);
      inputs << tex;
    }
    QImage image(64, 64, QImage::Format_ARGB32_Premultiplied);
    for (const QString& tex : inputs) {
      const auto metrics = math_render::measure(tex, true, 20);
      if (!metrics.ok) continue;
      QPainter painter(&image);
      math_render::paint(&painter, QPointF(0, 0), tex, true, 20, Qt::black);
    }
  }
  // A formula in a quote or a list item gets its container prefix exactly once
  // and keeps its lines when text in the same segment is edited.
  void formulaInContainerSurvivesAnEditBesideIt_data() {
    QTest::addColumn<QString>("markdown");
    QTest::addColumn<QString>("expected");
    const auto row = [](const char* name, const char* before, const char* after) {
      QTest::newRow(name) << QString::fromUtf8(before) << QString::fromUtf8(after);
    };
    row("quote-same-paragraph", "> word\n> $$\n> a % n\n> b\n> $$\n", "> wordZ\n> $$\n> a % n\n> b\n> $$\n");
    row("quote-own-paragraph", "> word\n>\n> $$\n> a\n> b\n> $$\n", "> wordZ\n> \n> $$\n> a\n> b\n> $$\n");
    row("quote-text-after", "> $$\n> a\n> b\n> $$\n> word\n", "> $$\n> a\n> b\n> $$\n> wordZ\n");
    row("callout", "> [!NOTE]\n> $$\n> a\n> b\n> $$\n> word\n", "> [!NOTE]\n> $$\n> a\n> b\n> $$\n> wordZ\n");
    row("quote-plus-line", "> word\n> $$\n> a\n> + b\n> $$\n", "> wordZ\n> $$\n> a\n> + b\n> $$\n");
    row("list-same-paragraph", "- word\n  $$\n  a % n\n  b\n  $$\n", "- wordZ\n  $$\n  a % n\n  b\n  $$\n");
    row("list-own-paragraph", "- word\n\n  $$\n  a % n\n  b\n  $$\n", "- wordZ\n  \n  $$\n  a % n\n  b\n  $$\n");
  }
  void formulaInContainerSurvivesAnEditBesideIt() {
    QFETCH(QString, markdown);
    QFETCH(QString, expected);
    DocumentView view; load(view, markdown); QVERIFY(view.revealText("word"));
    QTest::keyClick(&view, Qt::Key_Right);
    insert(view, "Z");
    QCOMPARE(save(markdown, view), expected);
  }
  // Text typed where the caret can rest but the writer never looked (the
  // paragraph that carries a table, a thematic break) is saved, or refused:
  // never only shown.
  void typedTextBesideTablesAndRulesIsSavedOrRefused_data() {
    QTest::addColumn<QString>("markdown");
    QTest::addColumn<QString>("anchor");
    QTest::addColumn<int>("move");
    const QString table = QStringLiteral("intro\n\n| a |\n|---|\n| 1 |\n");
    const QString rule = QStringLiteral("intro\n\n***\n\nouter\n");
    QTest::newRow("table-down") << table << QString("intro") << 0;
    QTest::newRow("table-right") << table << QString("intro") << 1;
    QTest::newRow("rule-down") << rule << QString("intro") << 0;
    QTest::newRow("rule-up") << rule << QString("outer") << 2;
    QTest::newRow("leading-table") << QString("| a |\n|---|\n| 1 |\n\ntail\n") << QString("tail") << 3;
    QTest::newRow("table-in-list") << QString("- item\n\n  | a |\n  |---|\n  | 1 |\n") << QString("item") << 0;
  }
  void typedTextBesideTablesAndRulesIsSavedOrRefused() {
    QFETCH(QString, markdown);
    QFETCH(QString, anchor);
    QFETCH(int, move);
    DocumentView view; load(view, markdown); QVERIFY(view.revealText(anchor));
    if (move == 0) { QTest::keyClick(&view, Qt::Key_Right); QTest::keyClick(&view, Qt::Key_Down); }
    if (move == 1) { QTest::keyClick(&view, Qt::Key_Right); QTest::keyClick(&view, Qt::Key_Right); }
    if (move == 2) { QTest::keyClick(&view, Qt::Key_Left); QTest::keyClick(&view, Qt::Key_Up); }
    if (move == 3) QTest::keyClick(&view, Qt::Key_Home, Qt::ControlModifier);
    insert(view, "ZZ");
    const bool shown = view.document()->toPlainText().contains("ZZ");
    const QString saved = save(markdown, view);
    QVERIFY2(saved.contains("ZZ") == shown, qPrintable(saved));
    // The table or the rule is still there.
    QVERIFY2(saved.contains("| 1 |") || saved.contains("***") || saved.contains("---"), qPrintable(saved));
  }
  // A display formula written on its own lines keeps them when text is typed
  // beside it: `%` starts a TeX comment, so one joined line lost `b`.
  void displayMathKeepsItsLinesBesideTypedText() {
    const QString md = QStringLiteral("intro\n\n$$\na % note\nb\n$$\n");
    DocumentView view; load(view, md); QVERIFY(view.revealText("intro"));
    QTest::keyClick(&view, Qt::Key_Right); QTest::keyClick(&view, Qt::Key_Right);
    insert(view, "Q");
    const QString saved = save(md, view);
    QVERIFY2(saved.contains("$$\na % note\nb\n$$"), qPrintable(saved));
    QVERIFY2(saved.contains("Q"), qPrintable(saved));
  }
  // TeX lines may start like Markdown blocks (`+ b`, `- b`, `# x`, `> q`,
  // `1. x`); the formula stays one formula, and an edit beside it leaves it be.
  void displayMathLinesMayStartLikeBlocks_data() {
    QTest::addColumn<QString>("formula");
    QTest::newRow("plus") << QString("$$\na\n+ b\n$$\n");
    QTest::newRow("minus") << QString("$$\na\n- b\n$$\n");
    QTest::newRow("markers") << QString("$$\n# x\n> y\n1. z\n= w\n$$\n");
  }
  void displayMathLinesMayStartLikeBlocks() {
    QFETCH(QString, formula);
    const auto blocks = test_helpers::planBlocks(formula);
    QCOMPARE(blocks.size(), 1);
    QCOMPARE(blocks.first().toObject().value("type").toString(), QString("paragraph"));
    const QString json = QString::fromUtf8(QJsonDocument(blocks).toJson(QJsonDocument::Compact));
    const QString tex = formula.mid(3, formula.size() - 6);
    QVERIFY2(json.contains(QString(tex).replace("\n", "\\n")), qPrintable(json));
    const QString md = formula + QStringLiteral("\nouter\n");
    DocumentView view; load(view, md); QVERIFY(view.revealText("outer"));
    QTest::keyClick(&view, Qt::Key_Right); insert(view, "Y");
    const QString saved = save(md, view);
    QVERIFY2(saved.startsWith(formula), qPrintable(saved));
    QVERIFY2(saved.contains("outerY"), qPrintable(saved));
  }
  // 2026-12-24 review: a closing `$$` taken for an opener turned the heading
  // and list between two formulas into text (`\# Title`, `\- one`), and a
  // formula in a quote or callout gained a `>` on every save (`> > a`).
  void displayMathReviewCases_data() {
    QTest::addColumn<QString>("markdown");
    QTest::addColumn<QString>("anchor");
    QTest::addColumn<QString>("kept");
    QTest::newRow("between-formulas") << QString("$$E = mc^2\n$$\n# Title\n- one\n- two\n$$\nF = ma\n$$\n")
                                      << QString("two") << QString("# Title\n- one\n- two");
    QTest::newRow("quote-same-paragraph") << QString("> quote\n> $$\n> a\n> b\n> $$\n") << QString("quote")
                                          << QString("> $$\n> a\n> b\n> $$");
    QTest::newRow("quote-own-paragraph") << QString("> quote\n>\n> $$\n> a\n> b\n> $$\n") << QString("quote")
                                         << QString("> $$\n> a\n> b\n> $$");
  }
  void displayMathReviewCases() {
    QFETCH(QString, markdown);
    QFETCH(QString, anchor);
    QFETCH(QString, kept);
    DocumentView view; load(view, markdown); QVERIFY(view.revealText(anchor));
    QTest::keyClick(&view, Qt::Key_End); insert(view, "Y");
    const QString saved = save(markdown, view);
    QVERIFY2(saved.contains(anchor + "Y"), qPrintable(saved));
    QVERIFY2(saved.contains(kept), qPrintable(saved));
    QVERIFY2(!saved.contains("> >") && !saved.contains("\\#") && !saved.contains("\\-"), qPrintable(saved));
  }
  // A style or smash command whose argument parses to nothing (`@`, `&`,
  // `\hline`) crashed MicroTeX with a null atom.
  void mathRenderSurvivesEmptyStyleArguments_data() {
    QTest::addColumn<QString>("tex");
    QTest::newRow("bb-at") << QString("\\mathbb{@}");
    QTest::newRow("cal-at") << QString("\\mathcal{@}");
    QTest::newRow("bb-amp") << QString("\\mathbb{&}");
    QTest::newRow("bb-hline") << QString("\\mathbb{\\hline}");
    QTest::newRow("matrix-bb") << QString("\\begin{matrix}\\mathbb & 1\\end{matrix}");
    QTest::newRow("aligned-smash") << QString("\\begin{aligned}\\smash &= 1\\end{aligned}");
  }
  void mathRenderSurvivesEmptyStyleArguments() {
    QFETCH(QString, tex);
    QImage image(64, 64, QImage::Format_ARGB32_Premultiplied);
    for (bool display : {false, true}) {
      const auto metrics = math_render::measure(tex, display, 20);
      if (!metrics.ok) continue;
      QPainter painter(&image);
      math_render::paint(&painter, QPointF(0, 0), tex, display, 20, Qt::black);
    }
    DocumentView view; load(view, QStringLiteral("$") + tex + QStringLiteral("$\n"));
    view.resize(400, 300); view.grab();
  }
  void inlineCodeMatchingDisplayMathSurvivesEdit() {
    {
      const QString md = QStringLiteral("word `$$a b$$` then $$\na\nb\n$$\n");
      DocumentView view; load(view, md); QVERIFY(view.revealText("word"));
      QTest::keyClick(&view, Qt::Key_Right); insert(view, "Z");
      const QString saved = save(md, view);
      QCOMPARE(saved, QStringLiteral("wordZ `$$a b$$` then $$\na\nb\n$$\n"));
      const auto blocks = test_helpers::planBlocks(saved);
      QCOMPARE(blocks.size(), 1);
      QCOMPARE(blocks.first().toObject().value("type").toString(), QString("paragraph"));
      const auto runs = blocks.first().toObject().value("runs").toArray();
      QStringList kinds;
      int mathCount = 0;
      QString codeText, mathSource;
      for (const auto& value : runs) {
        const auto run = value.toObject();
        const QString kind = run.value("kind").toString();
        kinds << kind;
        if (kind == "code") codeText = run.value("text").toString();
        if (kind == "math") { ++mathCount; mathSource = run.value("source").toString(); }
      }
      QCOMPARE(codeText, QStringLiteral("$$a b$$"));
      QCOMPARE(mathCount, 1);
      QCOMPARE(mathSource, QStringLiteral("$$\na\nb\n$$"));
      QVERIFY2(kinds.indexOf("code") < kinds.indexOf("math"), qPrintable(kinds.join(',')));
    }
    {
      const QString md = QStringLiteral("word $$a b$$ then $$\na\nb\n$$\n");
      DocumentView view; load(view, md); QVERIFY(view.revealText("word"));
      QTest::keyClick(&view, Qt::Key_Right); insert(view, "Z");
      const QString saved = save(md, view);
      const auto blocks = test_helpers::planBlocks(saved);
      QCOMPARE(blocks.size(), 1);
      QStringList sources;
      for (const auto& value : blocks.first().toObject().value("runs").toArray()) {
        const auto run = value.toObject();
        if (run.value("kind").toString() == "math") sources << run.value("source").toString();
      }
      QCOMPARE(sources, (QStringList{QStringLiteral("$$a b$$"), QStringLiteral("$$\na\nb\n$$")}));
      QCOMPARE(paragraphText(blocks.first().toObject()), QStringLiteral("wordZ  then "));
    }
    {
      const QString md = QStringLiteral("a $$\nx\ny\n$$ b $$\nx\ny\n$$ c\n");
      DocumentView view; load(view, md); QVERIFY(view.revealText("a"));
      QTest::keyClick(&view, Qt::Key_Right); insert(view, "Z");
      const QString saved = save(md, view);
      QCOMPARE(saved, QStringLiteral("aZ $$\nx\ny\n$$ b $$\nx\ny\n$$ c\n"));
      const auto blocks = test_helpers::planBlocks(saved);
      QCOMPARE(blocks.size(), 1);
      QStringList sources;
      for (const auto& value : blocks.first().toObject().value("runs").toArray()) {
        const auto run = value.toObject();
        if (run.value("kind").toString() == "math") sources << run.value("source").toString();
      }
      QCOMPARE(sources, (QStringList{QStringLiteral("$$\nx\ny\n$$"), QStringLiteral("$$\nx\ny\n$$")}));
      QCOMPARE(paragraphText(blocks.first().toObject()), QStringLiteral("aZ  b  c"));
    }
    {
      const QString md = QStringLiteral("word $$a\n+ b\n$$\n");
      DocumentView view; load(view, md); QVERIFY(view.revealText("word"));
      QTest::keyClick(&view, Qt::Key_Right);
      QTest::keyClick(&view, Qt::Key_Right);
      insert(view, "$");
      const QString saved = save(md, view);
      QCOMPARE(saved, QStringLiteral("word \\$$$a\n+ b\n$$\n"));
      const auto blocks = test_helpers::planBlocks(saved);
      QCOMPARE(blocks.size(), 1);
      QStringList sources;
      for (const auto& value : blocks.first().toObject().value("runs").toArray()) {
        const auto run = value.toObject();
        if (run.value("kind").toString() == "math") sources << run.value("source").toString();
      }
      QCOMPARE(sources, (QStringList{QStringLiteral("$$a\n+ b\n$$")}));
      QCOMPARE(paragraphText(blocks.first().toObject()), QStringLiteral("word $"));
    }
  }
  void adjacentMultilineDisplayMathSurvivesEdit() {
    const QString md = QStringLiteral("word $$a\n+ b\n$$ and $$c\n+ d\n$$\n");
    DocumentView view; load(view, md); QVERIFY(view.revealText("word"));
    QTest::keyClick(&view, Qt::Key_Right); insert(view, "Z");
    const QString saved = save(md, view);
    QVERIFY2(!saved.contains("\\$"), qPrintable(saved));
    const auto blocks = test_helpers::planBlocks(saved);
    QCOMPARE(blocks.size(), 1);
    QCOMPARE(blocks.first().toObject().value("type").toString(), QString("paragraph"));
    QStringList sources;
    for (const auto& value : blocks.first().toObject().value("runs").toArray()) {
      const auto run = value.toObject();
      if (run.value("kind").toString() == "math") sources << run.value("source").toString();
    }
    QCOMPARE(sources, (QStringList{QStringLiteral("$$a\n+ b\n$$"), QStringLiteral("$$c\n+ d\n$$")}));
    QCOMPARE(paragraphText(blocks.first().toObject()), QStringLiteral("wordZ  and "));
  }
  void htmlCommentWithDollarsDoesNotBreakFollowingMath_data() {
    QTest::addColumn<QString>("markdown");
    QTest::addColumn<QString>("comment");
    QTest::newRow("single-line") << QString("<!-- $$ -->\nword $$a\n+ b\n$$\n") << QString("<!-- $$ -->");
    QTest::newRow("multi-line") << QString("<!--\n$$\n-->\nword $$a\n+ b\n$$\n") << QString("<!--\n$$\n-->");
  }
  void htmlCommentWithDollarsDoesNotBreakFollowingMath() {
    QFETCH(QString, markdown);
    QFETCH(QString, comment);
    DocumentView view; load(view, markdown); QVERIFY(view.revealText("word"));
    QTest::keyClick(&view, Qt::Key_Right); insert(view, "Z");
    const QString saved = save(markdown, view);
    QVERIFY2(saved.contains(comment), qPrintable(saved));
    QVERIFY2(!saved.contains("\\$"), qPrintable(saved));
    const auto blocks = test_helpers::planBlocks(saved);
    QStringList sources;
    bool hasParagraph = false;
    for (const auto& b : blocks) {
      const auto obj = b.toObject();
      QVERIFY2(obj.value("type").toString() != "list", qPrintable(saved));
      if (obj.value("type").toString() == "paragraph") {
        hasParagraph = true;
        QCOMPARE(paragraphText(obj), QStringLiteral("wordZ "));
        for (const auto& value : obj.value("runs").toArray()) {
          const auto run = value.toObject();
          if (run.value("kind").toString() == "math") sources << run.value("source").toString();
        }
      }
    }
    QVERIFY2(hasParagraph, qPrintable(saved));
    QCOMPARE(sources, (QStringList{QStringLiteral("$$a\n+ b\n$$")}));
  }
  void listBlockCommentBeforeMathSurvivesEdit() {
    const QString md = QStringLiteral("- <!--\n\n  $$\n  -->\nword $$a\n+ b\n$$\n");
    DocumentView view; load(view, md); QVERIFY(view.revealText("word"));
    QTest::keyClick(&view, Qt::Key_Right); insert(view, "Z");
    const QString saved = save(md, view);
    QCOMPARE(saved, QString(md).replace("word", "wordZ"));
    const auto blocks = test_helpers::planBlocks(saved);
    QVERIFY(!blocks.isEmpty());
    const auto paragraph = blocks.last().toObject();
    QCOMPARE(paragraphText(paragraph), QStringLiteral("wordZ "));
    const auto runs = paragraph.value("runs").toArray();
    QCOMPARE(runs.size(), 2);
    QCOMPARE(runs.last().toObject().value("source").toString(), QStringLiteral("$$a\n+ b\n$$"));
  }
  void displayMathTrailingPunctuationStaysAttached_data() {
    QTest::addColumn<QString>("markdown");
    QTest::addColumn<QString>("anchor");
    QTest::addColumn<QString>("expected");
    QTest::addColumn<QString>("expectedSource");
    QTest::addColumn<QString>("expectedText");
    QTest::newRow("en-period") << QString("word $$a\n+ b\n$$.\n") << QString("word") << QString("wordZ $$a\n+ b\n$$.\n")
                               << QString("$$a\n+ b\n$$") << QString("wordZ .");
    QTest::newRow("zh-period") << QString("word $$a\n+ b\n$$。\n") << QString("word") << QString("wordZ $$a\n+ b\n$$。\n")
                               << QString("$$a\n+ b\n$$") << QString("wordZ 。");
    QTest::newRow("zh-comma-tail") << QString("word $$a\n+ b\n$$，说明。\n") << QString("word")
                                   << QString("wordZ $$a\n+ b\n$$，说明。\n") << QString("$$a\n+ b\n$$")
                                   << QString("wordZ ，说明。");
    QTest::newRow("en-comma-tail") << QString("word $$a\n+ b\n$$, next.\n") << QString("word")
                                   << QString("wordZ $$a\n+ b\n$$, next.\n") << QString("$$a\n+ b\n$$")
                                   << QString("wordZ , next.");
    QTest::newRow("softbreak-before") << QString("word\n$$a\n+ b\n$$.\n") << QString("word")
                                      << QString("wordZ\n$$a\n+ b\n$$.\n") << QString("$$a\n+ b\n$$")
                                      << QString("wordZ.");
    QTest::newRow("zh-no-space") << QString("公式$$a\n+ b\n$$。\n") << QString("公式")
                                 << QString("公式Z$$a\n+ b\n$$。\n") << QString("$$a\n+ b\n$$")
                                 << QString("公式Z。");
    QTest::newRow("zh-no-space-after") << QString("word $$a\n+ b\n$$的说明\n") << QString("word")
                                       << QString("wordZ $$a\n+ b\n$$的说明\n") << QString("$$a\n+ b\n$$")
                                       << QString("wordZ 的说明");
    QTest::newRow("zh-no-space-block-form") << QString("公式$$\na\n+ b\n$$。\n") << QString("公式")
                                            << QString("公式Z$$\na\n+ b\n$$。\n") << QString("$$\na\n+ b\n$$")
                                            << QString("公式Z。");
    QTest::newRow("symbol-adjacent") << QString("word `code`$$a\n+ b\n$$+1\n") << QString("word")
                                     << QString("wordZ `code`$$a\n+ b\n$$+1\n") << QString("$$a\n+ b\n$$")
                                     << QString("wordZ code+1");
  }
  void displayMathTrailingPunctuationStaysAttached() {
    QFETCH(QString, markdown);
    QFETCH(QString, anchor);
    QFETCH(QString, expected);
    QFETCH(QString, expectedSource);
    QFETCH(QString, expectedText);
    DocumentView view; load(view, markdown); QVERIFY(view.revealText(anchor));
    QTest::keyClick(&view, Qt::Key_Right); insert(view, "Z");
    const QString saved = save(markdown, view);
    QCOMPARE(saved, expected);
    const auto blocks = test_helpers::planBlocks(saved);
    QCOMPARE(blocks.size(), 1);
    const auto para = blocks.first().toObject();
    QCOMPARE(para.value("type").toString(), QString("paragraph"));
    QStringList sources;
    for (const auto& value : para.value("runs").toArray()) {
      const auto run = value.toObject();
      if (run.value("kind").toString() == "math") sources << run.value("source").toString();
    }
    QCOMPARE(sources, (QStringList{expectedSource}));
    QCOMPARE(paragraphText(para), expectedText);
  }
  void displayMathTrailingPunctuationInContainersAndStandalone() {
    {
      const QString md = QStringLiteral("> word $$a\n> + b\n> $$.\n");
      DocumentView view; load(view, md); QVERIFY(view.revealText("word"));
      QTest::keyClick(&view, Qt::Key_Right); insert(view, "Z");
      const QString saved = save(md, view);
      QCOMPARE(saved, QStringLiteral("> wordZ $$a\n> + b\n> $$.\n"));
      const auto blocks = test_helpers::planBlocks(saved);
      QCOMPARE(blocks.size(), 1);
      QCOMPARE(blocks.first().toObject().value("type").toString(), QString("quote"));
      const auto inner = blocks.first().toObject().value("blocks").toArray();
      QCOMPARE(inner.size(), 1);
      QCOMPARE(inner.first().toObject().value("type").toString(), QString("paragraph"));
      QStringList sources;
      for (const auto& value : inner.first().toObject().value("runs").toArray()) {
        const auto run = value.toObject();
        if (run.value("kind").toString() == "math") sources << run.value("source").toString();
      }
      QCOMPARE(sources, (QStringList{QStringLiteral("$$a\n+ b\n$$")}));
      QCOMPARE(paragraphText(inner.first().toObject()), QStringLiteral("wordZ ."));
    }
    {
      const QString md = QStringLiteral("- word $$a\n  + b\n  $$.\n");
      DocumentView view; load(view, md); QVERIFY(view.revealText("word"));
      QTest::keyClick(&view, Qt::Key_Right); insert(view, "Z");
      const QString saved = save(md, view);
      QCOMPARE(saved, QStringLiteral("- wordZ $$a\n  + b\n  $$.\n"));
      const auto blocks = test_helpers::planBlocks(saved);
      QCOMPARE(blocks.size(), 1);
      QCOMPARE(blocks.first().toObject().value("type").toString(), QString("list"));
      const auto items = blocks.first().toObject().value("items").toArray();
      QCOMPARE(items.size(), 1);
      const auto itemBlocks = items.first().toArray();
      QCOMPARE(itemBlocks.size(), 1);
      QCOMPARE(itemBlocks.first().toObject().value("type").toString(), QString("paragraph"));
      QStringList sources;
      for (const auto& value : itemBlocks.first().toObject().value("runs").toArray()) {
        const auto run = value.toObject();
        if (run.value("kind").toString() == "math") sources << run.value("source").toString();
      }
      QCOMPARE(sources, (QStringList{QStringLiteral("$$a\n+ b\n$$")}));
      QCOMPARE(paragraphText(itemBlocks.first().toObject()), QStringLiteral("wordZ ."));
    }
    {
      const QString md = QStringLiteral("$$\na\n+ b\n$$.\n");
      DocumentView view; load(view, md); QVERIFY(view.revealText("."));
      QTest::keyClick(&view, Qt::Key_Right); insert(view, "!");
      const QString saved = save(md, view);
      QCOMPARE(saved, QStringLiteral("$$\na\n+ b\n$$.!\n"));
      const auto blocks = test_helpers::planBlocks(saved);
      QCOMPARE(blocks.size(), 1);
      const auto para = blocks.first().toObject();
      QCOMPARE(para.value("type").toString(), QString("paragraph"));
      QStringList sources;
      for (const auto& value : para.value("runs").toArray()) {
        const auto run = value.toObject();
        if (run.value("kind").toString() == "math") sources << run.value("source").toString();
      }
      QCOMPARE(sources, (QStringList{QStringLiteral("$$\na\n+ b\n$$")}));
      QCOMPARE(paragraphText(para), QStringLiteral(".!"));
    }
  }
  void tableCarrierPreservesDisplayFormulaLines() {
    const QString md = "| a |\n|---|\n| 1 |\n\ntail\n";
    DocumentView view; load(view, md); QVERIFY(view.revealText("tail"));
    QTest::keyClick(&view, Qt::Key_Home, Qt::ControlModifier);
    QVERIFY(view.insertMath());
    QVERIFY(view.mathEditorOpen());
    view.setMathEditorText("a % note\nb");
    view.commitMathEditor(true);
    const QString saved = save(md, view);
    QVERIFY2(saved.startsWith("$$\na % note\nb\n$$\n\n| a |"), qPrintable(saved));
    const auto blocks = test_helpers::planBlocks(saved);
    QCOMPARE(blocks.size(), 3);
    QCOMPARE(blocks.at(1).toObject().value("type").toString(), QString("table"));
  }

  void tableCarrierParagraphPreservesOuterSpaces() {
    {
      const QString md = QStringLiteral("| a |\n|---|\n| 1 |\n\ntail\n");
      DocumentView view; load(view, md); QVERIFY(view.revealText("tail"));
      QTest::keyClick(&view, Qt::Key_Home, Qt::ControlModifier);
      insert(view, "  Z  ");
      const QString saved = save(md, view);
      const auto blocks = test_helpers::planBlocks(saved);
      QCOMPARE(blocks.size(), 3);
      QCOMPARE(blocks.at(0).toObject().value("type").toString(), QString("paragraph"));
      QCOMPARE(paragraphText(blocks.at(0).toObject()), QStringLiteral("  Z  "));
      QCOMPARE(blocks.at(1).toObject().value("type").toString(), QString("table"));
      QCOMPARE(blocks.at(2).toObject().value("type").toString(), QString("paragraph"));
      QCOMPARE(paragraphText(blocks.at(2).toObject()), QStringLiteral("tail"));
    }
    {
      const QString md = QStringLiteral("| a |\n|---|\n| 1 |\n\ntail\n");
      DocumentView view; load(view, md); QVERIFY(view.revealText("tail"));
      QTest::keyClick(&view, Qt::Key_Right); insert(view, "X");
      const QString saved = save(md, view);
      const auto blocks = test_helpers::planBlocks(saved);
      QCOMPARE(blocks.size(), 2);
      QCOMPARE(blocks.at(0).toObject().value("type").toString(), QString("table"));
      QCOMPARE(blocks.at(1).toObject().value("type").toString(), QString("paragraph"));
      QCOMPARE(paragraphText(blocks.at(1).toObject()), QStringLiteral("tailX"));
    }
    {
      const QString md = QStringLiteral("- item\n\n  | a |\n  |---|\n  | 1 |\n");
      DocumentView view; load(view, md); QVERIFY(view.revealText("item"));
      QTest::keyClick(&view, Qt::Key_Right);
      QTest::keyClick(&view, Qt::Key_Down);
      insert(view, "  Z  ");
      const QString saved = save(md, view);
      const auto blocks = test_helpers::planBlocks(saved);
      QCOMPARE(blocks.size(), 1);
      QCOMPARE(blocks.first().toObject().value("type").toString(), QString("list"));
      const auto items = blocks.first().toObject().value("items").toArray();
      QCOMPARE(items.size(), 1);
      const auto itemBlocks = items.first().toArray();
      QCOMPARE(itemBlocks.size(), 3);
      QCOMPARE(itemBlocks.at(0).toObject().value("type").toString(), QString("paragraph"));
      QCOMPARE(paragraphText(itemBlocks.at(0).toObject()), QStringLiteral("item"));
      QCOMPARE(itemBlocks.at(1).toObject().value("type").toString(), QString("paragraph"));
      QCOMPARE(paragraphText(itemBlocks.at(1).toObject()), QStringLiteral("  Z  "));
      QCOMPARE(itemBlocks.at(2).toObject().value("type").toString(), QString("table"));
    }
  }
  void standaloneMathSeparatesFormattedAdjacentText() {
    const QString md = QStringLiteral("intro\n\n$$\na % note\nb\n$$\n");
    {
      DocumentView view; load(view, md); QVERIFY(view.revealText("intro"));
      QTest::keyClick(&view, Qt::Key_Right);
      QTest::keyClick(&view, Qt::Key_Right);
      QTest::keyClick(&view, Qt::Key_Right);
      insert(view, "bold");
      QVERIFY(view.revealText("bold"));
      QTest::keyClick(&view, Qt::Key_B, Qt::ControlModifier);
      const QString saved = save(md, view);
      QCOMPARE(saved, QStringLiteral("intro\n\n$$\na % note\nb\n$$\n\n**bold**\n"));
      const auto blocks = test_helpers::planBlocks(saved);
      QCOMPARE(blocks.size(), 3);
      QCOMPARE(paragraphText(blocks.at(0).toObject()), QStringLiteral("intro"));
      QStringList sources;
      for (const auto& value : blocks.at(1).toObject().value("runs").toArray()) {
        const auto run = value.toObject();
        if (run.value("kind").toString() == "math") sources << run.value("source").toString();
      }
      QCOMPARE(sources, (QStringList{QStringLiteral("$$\na % note\nb\n$$")}));
      QCOMPARE(paragraphText(blocks.at(2).toObject()), QStringLiteral("bold"));
    }
    {
      DocumentView view; load(view, md); QVERIFY(view.revealText("intro"));
      QTest::keyClick(&view, Qt::Key_Right);
      QTest::keyClick(&view, Qt::Key_Right);
      insert(view, "lead");
      QVERIFY(view.revealText("lead"));
      QTest::keyClick(&view, Qt::Key_B, Qt::ControlModifier);
      const QString saved = save(md, view);
      QCOMPARE(saved, QStringLiteral("intro\n\n**lead**\n\n$$\na % note\nb\n$$\n"));
      const auto blocks = test_helpers::planBlocks(saved);
      QCOMPARE(blocks.size(), 3);
      QCOMPARE(paragraphText(blocks.at(0).toObject()), QStringLiteral("intro"));
      QCOMPARE(paragraphText(blocks.at(1).toObject()), QStringLiteral("lead"));
      QStringList sources;
      for (const auto& value : blocks.at(2).toObject().value("runs").toArray()) {
        const auto run = value.toObject();
        if (run.value("kind").toString() == "math") sources << run.value("source").toString();
      }
      QCOMPARE(sources, (QStringList{QStringLiteral("$$\na % note\nb\n$$")}));
    }
    {
      DocumentView view; load(view, md); QVERIFY(view.revealText("intro"));
      QTest::keyClick(&view, Qt::Key_Right);
      QTest::keyClick(&view, Qt::Key_Right);
      QTest::keyClick(&view, Qt::Key_Right);
      insert(view, ".");
      const QString saved = save(md, view);
      QCOMPARE(saved, QStringLiteral("intro\n\n$$\na % note\nb\n$$.\n"));
      const auto blocks = test_helpers::planBlocks(saved);
      QCOMPARE(blocks.size(), 2);
      QCOMPARE(paragraphText(blocks.at(0).toObject()), QStringLiteral("intro"));
      QStringList sources;
      for (const auto& value : blocks.at(1).toObject().value("runs").toArray()) {
        const auto run = value.toObject();
        if (run.value("kind").toString() == "math") sources << run.value("source").toString();
      }
      QCOMPARE(sources, (QStringList{QStringLiteral("$$\na % note\nb\n$$")}));
      QCOMPARE(paragraphText(blocks.at(1).toObject()), QStringLiteral("."));
    }
  }

  void imageTransferExtractRenderAndExport() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    const QString notesDir = root + QStringLiteral("/notes");
    const QString docPath = notesDir + QStringLiteral("/doc.md");
    const QString greenPath = notesDir + QStringLiteral("/assets/green.png");

    const QColor green(0x22, 0xaa, 0x44);
    QVERIFY(test_helpers::writeSolidPng(greenPath, 24, 24, green));
    const QByteArray originalPng = test_helpers::readBytes(greenPath);
    QVERIFY(!originalPng.isEmpty());
    const QString expectedHash =
        QString::fromLatin1(QCryptographicHash::hash(originalPng, QCryptographicHash::Sha256).toHex());
    QCOMPARE(expectedHash.size(), 64);
    const QString greenUri =
        QStringLiteral("data:image/png;base64,") + QString::fromLatin1(originalPng.toBase64());

    const QString embedded = QStringLiteral(
        "# Images\n\n"
        "![green](%1 \"Logo\")\n\n"
        "![ref1][r] and ![ref2][r]\n\n"
        "<img src=\"%1\" width=\"24\" alt=\"html-green\" />\n\n"
        "![bad](data:image/png;base64,aGVsbG8gd29ybGQgbm90IGEgcG5n)\n\n"
        "![svg](data:image/svg+xml;base64,PHN2Zz48L3N2Zz4=)\n\n"
        "![local](assets/green.png)\n\n"
        "![remote](https://example.com/pic.png)\n\n"
        "Inline code `![code](%1)` and `<img src=\"%1\">`.\n\n"
        "```markdown\n"
        "![fenced](%1)\n"
        "<img src=\"%1\" />\n"
        "```\n\n"
        "<!-- <img src=\"%1\" /> -->\n\n"
        "Tail\n\n"
        "[r]: %1 \"RefLogo\"\n")
                                 .arg(greenUri);
    QVERIFY(test_helpers::writeBytes(docPath, embedded.toUtf8()));

    // 1. Embedded data:image renders in DocumentView (even without a saved document path)
    //    and survives editing + HTML export.
    {
      DocumentView view;
      view.resize(640, 480);
      view.setPlan(bridge::planFor(embedded).value("plan").toObject(), QString());
      view.show();
      QCoreApplication::processEvents();
      const QImage painted = view.viewport()->grab().toImage();
      QVERIFY2(test_helpers::countNearColor(painted, green, 25) > 100,
               "embedded data:image PNG must paint in DocumentView");
      QVERIFY(view.revealText("Tail"));
      QTest::keyClick(&view, Qt::Key_End);
      insert(view, "!");
      const QString edited = save(embedded, view);
      QVERIFY(edited.contains(QStringLiteral("![green](data:image/png;base64,")));
      QVERIFY(edited.contains(QStringLiteral("Tail!")));
    }
    {
      const QJsonObject htmlExport = bridge::exportHtml(embedded);
      QVERIFY(htmlExport.value("ok").toBool());
      bool sawDataImagePart = false;
      for (const auto& partVal : htmlExport.value("parts").toArray()) {
        const QJsonObject part = partVal.toObject();
        if (part.value("image").toString().startsWith(QStringLiteral("data:image/png;base64,"))) {
          sawDataImagePart = true;
          break;
        }
      }
      QVERIFY2(sawDataImagePart, "HTML export must retain embedded data:image URIs");
    }

    // 2. Scan embedded images for extraction: excludes code, comments, local & remote refs.
    const QJsonObject extractScan = bridge::scanImageTransfer(docPath, embedded);
    QVERIFY2(extractScan.value("ok").toBool(), qPrintable(QJsonDocument(extractScan).toJson()));
    const QJsonArray extractItems = extractScan.value("items").toArray();
    QCOMPARE(extractItems.size(), 6);
    QJsonArray extractIds;
    QStringList blockedReasons;
    for (const auto& value : extractItems) {
      const QJsonObject item = value.toObject();
      // Scan payload must not echo full base64 strings.
      QVERIFY(item.value("displaySource").toString().size() < 128);
      if (item.value("selectable").toBool()) {
        QCOMPARE(item.value("width").toInt(), 24);
        QCOMPARE(item.value("height").toInt(), 24);
        QCOMPARE(item.value("mime").toString(), QStringLiteral("image/png"));
        QCOMPARE(item.value("contentHash").toString(), expectedHash);
        extractIds.append(item.value("id").toInt());
      } else {
        blockedReasons.append(item.value("reasonCode").toString());
      }
    }
    QCOMPARE(extractIds.size(), 4);
    QVERIFY(blockedReasons.contains(QStringLiteral("INVALID_IMAGE")));
    QVERIFY(blockedReasons.contains(QStringLiteral("UNSUPPORTED_IMAGE_TYPE")));

    // 3. Reject extraction outside the document directory.
    const QJsonObject escapeReply = bridge::extractImages(docPath, root, embedded, extractIds);
    QVERIFY(!escapeReply.value("ok").toBool());
    QCOMPARE(escapeReply.value("code").toString(), QStringLiteral("TARGET_OUTSIDE_DOCUMENT"));

    // 4. Extract to an existing folder inside the document directory without overwriting an existing file.
    const QString outDir = notesDir + QStringLiteral("/doc.assets");
    const QString collidingFile = outDir + QStringLiteral("/green.png");
    QVERIFY(test_helpers::writeBytes(collidingFile, QByteArrayLiteral("do-not-overwrite")));

    const QJsonObject extractedReply = bridge::extractImages(docPath, outDir, embedded, extractIds);
    QVERIFY2(extractedReply.value("ok").toBool(), qPrintable(QJsonDocument(extractedReply).toJson()));
    QVERIFY(extractedReply.value("changed").toBool());
    QCOMPARE(extractedReply.value("converted").toInt(), 4);
    QCOMPARE(extractedReply.value("writtenFiles").toInt(), 1);
    QCOMPARE(extractedReply.value("reusedFiles").toInt(), 3);
    QCOMPARE(extractedReply.value("createdDir").toString(), QString());
    const QJsonArray files = extractedReply.value("files").toArray();
    QCOMPARE(files.size(), 1);
    const QString writtenFile = files.first().toString();
    QVERIFY2(QFileInfo(writtenFile).isAbsolute(), qPrintable(writtenFile));
    QCOMPARE(test_helpers::readBytes(writtenFile), originalPng);
    QCOMPARE(test_helpers::readBytes(collidingFile), QByteArrayLiteral("do-not-overwrite"));

    const QString extractedMd = extractedReply.value("content").toString();
    QCOMPARE(extractedReply.value("afterUtf8Bytes").toInteger(), qint64(extractedMd.toUtf8().size()));
    QVERIFY(extractedMd.contains(QStringLiteral("![green](doc.assets/green-2.png \"Logo\")")));
    QVERIFY(extractedMd.contains(QStringLiteral("[r]: doc.assets/green-2.png \"RefLogo\"")));
    QVERIFY(extractedMd.contains(QStringLiteral("![ref1][r] and ![ref2][r]")));
    QVERIFY(extractedMd.contains(
        QStringLiteral("<img src=\"doc.assets/green-2.png\" width=\"24\" alt=\"html-green\" />")));
    QVERIFY(extractedMd.contains(QStringLiteral("`![code](%1)`").arg(greenUri)));
    QVERIFY(extractedMd.contains(QStringLiteral("```markdown\n![fenced](%1)\n<img src=\"%1\" />\n```").arg(greenUri)));
    QVERIFY(extractedMd.contains(QStringLiteral("<!-- <img src=\"%1\" /> -->").arg(greenUri)));
    QVERIFY(extractedMd.contains(QStringLiteral("![remote](https://example.com/pic.png)")));

    // 5. Extracted relative images render again in DocumentView.
    DocumentView reloaded;
    reloaded.resize(640, 480);
    reloaded.setPlan(bridge::planFor(extractedMd).value("plan").toObject(), docPath);
    reloaded.show();
    QCoreApplication::processEvents();
    QVERIFY2(test_helpers::countNearColor(reloaded.viewport()->grab().toImage(), green, 25) > 100,
             "extracted relative PNG must paint in DocumentView");
  }

  void imageTransferPartialReferenceAndValidationGuards() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dir = temp.path();
    const QString docPath = dir + QStringLiteral("/note.md");
    const QString bluePath = dir + QStringLiteral("/blue.png");
    const QString redPath = dir + QStringLiteral("/red.png");

    QVERIFY(test_helpers::writeSolidPng(bluePath, 8, 8, QColor(0x11, 0x66, 0xcc)));
    QVERIFY(test_helpers::writeSolidPng(redPath, 8, 8, QColor(0xcc, 0x33, 0x22)));
    const QByteArray blueBytes = test_helpers::readBytes(bluePath);
    const QByteArray redBytes = test_helpers::readBytes(redPath);
    const QString blueUri = QStringLiteral("data:image/png;base64,") + QString::fromLatin1(blueBytes.toBase64());
    const QString redUri = QStringLiteral("data:image/png;base64,") + QString::fromLatin1(redBytes.toBase64());

    const QString md = QStringLiteral(
        "![first][p] and ![second][p]\n\n"
        "![sharedImg][s] and [sharedLink][s]\n\n"
        "![bad](data:image/png;base64,aGVsbG8gd29ybGQgbm90IGEgcG5n)\n\n"
        "[p]: %1 \"Pic\"\n"
        "[s]: %2\n")
                           .arg(blueUri, redUri);
    QVERIFY(test_helpers::writeBytes(docPath, md.toUtf8()));

    const QJsonObject scan = bridge::scanImageTransfer(docPath, md);
    QVERIFY2(scan.value("ok").toBool(), qPrintable(QJsonDocument(scan).toJson()));
    const QJsonArray items = scan.value("items").toArray();
    QCOMPARE(items.size(), 4);
    QVERIFY(items.at(0).toObject().value("selectable").toBool());
    QVERIFY(items.at(1).toObject().value("selectable").toBool());
    QVERIFY(items.at(2).toObject().value("selectable").toBool());
    QVERIFY(items.at(2).toObject().value("sharedWithLink").toBool());
    QVERIFY(!items.at(3).toObject().value("selectable").toBool());
    QCOMPARE(items.at(3).toObject().value("reasonCode").toString(), QStringLiteral("INVALID_IMAGE"));

    // Selecting only one use of [p] and the shared [s] expands both inline and keeps both definitions intact.
    const QJsonObject partial = bridge::extractImages(docPath, QStringLiteral("nested/partial"), md, QJsonArray{0, 2, 3});
    QVERIFY2(partial.value("ok").toBool(), qPrintable(QJsonDocument(partial).toJson()));
    QVERIFY(partial.value("changed").toBool());
    QCOMPARE(partial.value("converted").toInt(), 2);
    QCOMPARE(partial.value("skipped").toInt(), 1);
    QCOMPARE(partial.value("writtenFiles").toInt(), 2);
    QCOMPARE(partial.value("reusedFiles").toInt(), 0);
    const QString createdDir = partial.value("createdDir").toString();
    QVERIFY(!createdDir.isEmpty());
    QCOMPARE(QFileInfo(createdDir).fileName(), QStringLiteral("nested"));
    const QJsonArray files = partial.value("files").toArray();
    QCOMPARE(files.size(), 2);
    for (const auto& f : files) {
      const QString filePath = f.toString();
      QVERIFY2(QFileInfo(filePath).isAbsolute() && QFileInfo::exists(filePath), qPrintable(filePath));
    }

    const QString updated = partial.value("content").toString();
    QVERIFY(updated.contains(QStringLiteral("![first](nested/partial/first.png \"Pic\")")));
    QVERIFY(updated.contains(QStringLiteral("and ![second][p]")));
    QVERIFY(updated.contains(QStringLiteral("![sharedImg](nested/partial/sharedImg.png)")));
    QVERIFY(updated.contains(QStringLiteral("and [sharedLink][s]")));
    QVERIFY(updated.contains(QStringLiteral("[p]: %1 \"Pic\"").arg(blueUri)));
    QVERIFY(updated.contains(QStringLiteral("[s]: %1").arg(redUri)));
    QVERIFY(updated.contains(QStringLiteral("![bad](data:image/png;base64,aGVsbG8gd29ybGQgbm90IGEgcG5n)")));
  }

  void imageTransferDialogDedupEstimateAndRollback() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString notesDir = temp.path() + QStringLiteral("/notes");
    const QString docPath = notesDir + QStringLiteral("/doc.md");
    const QString imgAPath = notesDir + QStringLiteral("/a.png");
    const QString imgBPath = notesDir + QStringLiteral("/b.png");

    QVERIFY(test_helpers::writeSolidPng(imgAPath, 8, 8, QColor(0x22, 0xaa, 0x44)));
    QVERIFY(test_helpers::writeSolidPng(imgBPath, 8, 8, QColor(0xaa, 0x44, 0x22)));
    const QString uriA =
        QStringLiteral("data:image/png;base64,") + QString::fromLatin1(test_helpers::readBytes(imgAPath).toBase64());
    const QString uriB =
        QStringLiteral("data:image/png;base64,") + QString::fromLatin1(test_helpers::readBytes(imgBPath).toBase64());

    // First two images share identical contentHash+mime, with very different alt lengths.
    const QString md = QStringLiteral(
        "![very-long-first-image-name](%1)\n"
        "![x](%1)\n"
        "![other](%2)\n")
                           .arg(uriA, uriB);
    QVERIFY(test_helpers::writeBytes(docPath, md.toUtf8()));

    auto runDialogWithFolder = [&](const QString& targetFolder, bool verifyControls, QString* capturedEstimate) {
      bool drove = false;
      QTimer driver;
      connect(&driver, &QTimer::timeout, this, [&] {
        if (drove) return;
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto* list = dialog->findChild<QListWidget*>(QStringLiteral("imageTransferList"));
        auto* apply = dialog->findChild<QPushButton*>(QStringLiteral("primaryButton"));
        auto* folderEdit = dialog->findChild<QLineEdit*>();
        auto* selectAll = dialog->findChild<QCheckBox*>();
        auto* estimateLabel = dialog->findChild<QLabel*>(QStringLiteral("sizeEstimateLabel"));
        if (!list || !apply || !folderEdit || !selectAll || !estimateLabel) {
          dialog->reject();
          return;
        }
        drove = true;

        if (verifyControls) {
          // Tri-state select-all checkbox transitions: Checked -> PartiallyChecked -> Unchecked -> Checked.
          if (selectAll->checkState() != Qt::Checked) { dialog->reject(); return; }
          list->item(0)->setCheckState(Qt::Unchecked);
          if (selectAll->checkState() != Qt::PartiallyChecked) { dialog->reject(); return; }
          for (int i = 0; i < list->count(); ++i) list->item(i)->setCheckState(Qt::Unchecked);
          if (selectAll->checkState() != Qt::Unchecked || apply->isEnabled()) { dialog->reject(); return; }
          selectAll->click();
          if (selectAll->checkState() != Qt::Checked) { dialog->reject(); return; }

          // Escape path outside document directory must disable apply.
          folderEdit->setText(QStringLiteral("../escape"));
          if (apply->isEnabled()) { dialog->reject(); return; }
        }

        folderEdit->setText(targetFolder);
        if (!apply->isEnabled()) { dialog->reject(); return; }
        if (capturedEstimate) *capturedEstimate = estimateLabel->text();
        apply->click();
      });
      driver.start(15);
      auto result = image_transfer::run(nullptr, docPath, md);
      driver.stop();
      return result;
    };

    // 1. Relative target folder inside doc dir: verify dedup size estimate & partial rollback with modified file.
    QString estimateText;
    const auto res = runDialogWithFolder(QStringLiteral("rollback_root/sub"), true, &estimateText);
    QVERIFY(res.has_value());
    QCOMPARE(res->writtenFiles.size(), 2);
    QVERIFY(!res->createdDir.isEmpty());
    QCOMPARE(QFileInfo(res->createdDir).fileName(), QStringLiteral("rollback_root"));
    const qint64 actualBytes = res->content.toUtf8().size();
    QVERIFY2(estimateText.contains(QStringLiteral("%1 B").arg(actualBytes)),
             qPrintable(QStringLiteral("estimate='%1', actual=%2").arg(estimateText).arg(actualBytes)));

    // Modify first extracted file; rollback must preserve it, delete the untouched second file,
    // keep non-empty created directories, and report the preserved path as remaining.
    const QString modifiedFile = res->writtenFiles.at(0).path;
    const QString untouchedFile = res->writtenFiles.at(1).path;
    QVERIFY(test_helpers::writeBytes(modifiedFile, QByteArrayLiteral("modified-by-user")));

    const QStringList leftover = image_transfer::rollbackExtracted(*res);
    QCOMPARE(leftover, QStringList{modifiedFile});
    QVERIFY(QFileInfo::exists(modifiedFile));
    QCOMPARE(test_helpers::readBytes(modifiedFile), QByteArrayLiteral("modified-by-user"));
    QVERIFY(!QFileInfo::exists(untouchedFile));
    QVERIFY(QFileInfo::exists(res->createdDir));
    QVERIFY(QFileInfo::exists(notesDir + QStringLiteral("/rollback_root/sub")));

    // 2. Untouched extracted files in newly created nested directories: full rollback stops at createdDir.
    const auto resClean = runDialogWithFolder(QStringLiteral("clean_root/nested"), false, nullptr);
    QVERIFY(resClean.has_value());
    QCOMPARE(resClean->writtenFiles.size(), 2);
    QCOMPARE(QFileInfo(resClean->createdDir).fileName(), QStringLiteral("clean_root"));

    const QStringList leftoverClean = image_transfer::rollbackExtracted(*resClean);
    QVERIFY2(leftoverClean.isEmpty(), qPrintable(leftoverClean.join(QStringLiteral(", "))));
    for (const auto& f : resClean->writtenFiles) QVERIFY(!QFileInfo::exists(f.path));
    QVERIFY(!QFileInfo::exists(notesDir + QStringLiteral("/clean_root/nested")));
    QVERIFY(!QFileInfo::exists(resClean->createdDir));
    QVERIFY(QFileInfo::exists(notesDir));

    // 3. Pre-existing empty directory: createdDir is empty, so rollback deletes files but keeps the directory.
    const QString existingDir = notesDir + QStringLiteral("/existing_empty");
    QVERIFY(QDir().mkpath(existingDir));
    const auto resExisting = runDialogWithFolder(existingDir, false, nullptr);
    QVERIFY(resExisting.has_value());
    QVERIFY(resExisting->createdDir.isEmpty());
    QCOMPARE(resExisting->writtenFiles.size(), 2);

    auto unverified = *resExisting;
    unverified.writtenFiles.resize(1);
    unverified.writtenFiles.first().sha256.clear();
    QCOMPARE(image_transfer::rollbackExtracted(unverified), QStringList{unverified.writtenFiles.first().path});
    QVERIFY(QFileInfo::exists(unverified.writtenFiles.first().path));

    const QStringList leftoverExisting = image_transfer::rollbackExtracted(*resExisting);
    QVERIFY2(leftoverExisting.isEmpty(), qPrintable(leftoverExisting.join(QStringLiteral(", "))));
    for (const auto& f : resExisting->writtenFiles) QVERIFY(!QFileInfo::exists(f.path));
    QVERIFY(QFileInfo::exists(existingDir));
  }
};
QTEST_MAIN(SerializationRegressions)
#include "serialization_regressions.moc"
