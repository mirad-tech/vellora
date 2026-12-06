#include <QtWidgets>
#include <QtTest>
#include "bridge.h"
#include "document_view.h"

class SerializationRegressions : public QObject {
  Q_OBJECT
  static QString save(const QString& original, const DocumentView& view) {
    QJsonArray edits;
    for (const auto& edit : view.pendingEdits())
      edits.append(QJsonObject{{"index", edit.first}, {"markdown", edit.second}});
    const auto result = bridge::spliceSegments(original, edits);
    if (!result.value("ok").toBool() || result.value("applied").toInt(-1) != edits.size()) return {};
    return result.value("content").toString();
  }
  static void load(DocumentView& view, const QString& original) {
    view.resize(820, 900);
    view.setPlan(bridge::planFor(original).value("plan").toObject(), QString());
    view.show(); view.setFocus();
    QCoreApplication::processEvents();
  }
  static void insert(DocumentView& view, const QString& text) {
    QInputMethodEvent event; event.setCommitString(text);
    QApplication::sendEvent(&view, &event);
    QCoreApplication::processEvents();
  }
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
    QTest::keyClick(&view, Qt::Key_Backspace);  // leaves the list
    QTest::keyClick(&view, Qt::Key_Backspace);  // joins the line above
    QVERIFY(view.document()->toPlainText().contains("1. first\n2. second\n3. third"));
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
};
QTEST_MAIN(SerializationRegressions)
#include "serialization_regressions.moc"
