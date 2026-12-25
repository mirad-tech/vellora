#include <QtWidgets>
#include <QtTest>
#include <QPainter>
#include <QImage>
#include "bridge.h"
#include "document_view.h"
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
};
QTEST_MAIN(SerializationRegressions)
#include "serialization_regressions.moc"
