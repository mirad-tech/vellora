#include <QtWidgets>
#include <QtTest>
#include <algorithm>
#include "bridge.h"
#include "document_view.h"
#include "theme.h"
#include "test_helpers.h"
#include "ui_text.h"

class FidelityRegressions : public QObject {
  Q_OBJECT
  static void load(DocumentView& v, const QString& source) { test_helpers::loadDocument(v, source); v.relayout(); }
  static QString save(DocumentView& v, const QString& source) { return test_helpers::spliceDraft(v, source); }
  static void commit(DocumentView& v, const QString& text) { test_helpers::commitIme(&v, text, 0, 0, true); }
  static bool appendAfter(DocumentView& v, const QString& text, const QString& addition = "!") {
    if (!v.revealText(text)) return false;
    QTest::keyClick(&v, Qt::Key_Right);
    commit(v, addition);
    return true;
  }
  static QJsonArray blocks(const QString& source) { return test_helpers::planBlocks(source); }
  static QString visibleText(DocumentView& v) {
    QString out; for(auto b=v.document()->begin();b.isValid();b=b.next())if(b.isVisible())out+=b.text()+"\n";return out.replace(QChar::LineSeparator, QLatin1Char('\n'));
  }
  static QList<qreal> quoteXs(DocumentView& v) {
    v.relayout(); QList<qreal> values; for(const auto& q:v.quoteBars_)if(std::none_of(values.cbegin(),values.cend(),[&](qreal x){return qAbs(x-q.rect.x())<0.1;}))values.append(q.rect.x());std::sort(values.begin(),values.end());return values;
  }
 private slots:
  void wholeParagraphReplacementKeepsOwnFont_data() {
    QTest::addColumn<QString>("source");
    QTest::newRow("after-h1") << QString("# Heading\n\nOriginal paragraph.\n\n| A | B |\n| --- | --- |\n| one | two |\n");
    QTest::newRow("after-bold") << QString("**Bold preceding paragraph**\n\nOriginal paragraph.\n");
    QTest::newRow("first-paragraph") << QString("Original paragraph.\n\nFollowing text.\n");
    QTest::newRow("quote") << QString("# Heading\n\n> Original paragraph.\n");
    QTest::newRow("heading") << QString("Plain body.\n\n## Original paragraph.\n");
    QTest::newRow("code") << QString("# Heading\n\n```text\nOriginal paragraph.\n```\n");
    QTest::newRow("table-body") << QString("# Heading\n\n| A | B |\n| --- | --- |\n| Original paragraph. | two |\n");
    QTest::newRow("table-header") << QString("# Heading\n\n| Original paragraph. | B |\n| --- | --- |\n| one | two |\n");
  }
  void wholeParagraphReplacementKeepsOwnFont() {
    QFETCH(QString,source); DocumentView v; load(v,source);
    auto found=v.document()->find("Original paragraph."); QVERIFY(!found.isNull());
    const auto expected=found.charFormat(); const auto blockFormat=found.blockFormat();
    v.restoreSelectionState({found.selectionEnd(),found.selectionEnd()});
    QTest::keyClick(&v,Qt::Key_Home,Qt::ShiftModifier);
    QCOMPARE(v.selectedText(),QString("Original paragraph."));
    commit(v,"Replacement paragraph.");
    auto changed=v.document()->find("Replacement paragraph."); QVERIFY(!changed.isNull());
    QCOMPARE(changed.charFormat().font().pixelSize(),expected.font().pixelSize());
    QCOMPARE(changed.charFormat().fontWeight(),expected.fontWeight());
    QCOMPARE(changed.blockFormat().headingLevel(),blockFormat.headingLevel());
    const QString saved=save(v,source);
    QCOMPARE(saved,QString(source).replace("Original paragraph.","Replacement paragraph."));
    DocumentView reopened; load(reopened,saved);
    auto again=reopened.document()->find("Replacement paragraph.");
    QCOMPARE(again.charFormat().font().pixelSize(),expected.font().pixelSize());
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier); QCOMPARE(save(v,source),source);
    QTest::keyClick(&v,Qt::Key_Y,Qt::ControlModifier); QCOMPARE(save(v,source),saved);
  }
  void wholeParagraphPreeditCancelCommitAndSeparateDelete() {
    const QString source=QStringLiteral("# 标题\n\n原来的中文段落。\n\n后面的段落。\n");
    DocumentView v; load(v,source);
    auto select=[&]{auto c=v.document()->find(QStringLiteral("原来的中文段落。"));QVERIFY(!c.isNull());v.restoreSelectionState({c.selectionEnd(),c.selectionEnd()});QTest::keyClick(&v,Qt::Key_Home,Qt::ShiftModifier);};
    select();
    QInputMethodEvent preedit(QStringLiteral("zhongwen"),{}); QApplication::sendEvent(&v,&preedit); QCoreApplication::processEvents();
    QVERIFY(v.isComposing()); QCOMPARE(save(v,source),source);
    QInputMethodEvent cancel; QApplication::sendEvent(&v,&cancel); QCoreApplication::processEvents();
    QVERIFY(!v.isComposing()); QCOMPARE(save(v,source),source);
    select(); QApplication::sendEvent(&v,&preedit); commit(v,QStringLiteral("新的中文段落。"));
    auto changed=v.document()->find(QStringLiteral("新的中文段落。"));QVERIFY(!changed.isNull());
    QCOMPARE(changed.charFormat().font().pixelSize(),16); QCOMPARE(changed.charFormat().fontWeight(),int(QFont::Normal));
    QCOMPARE(save(v,source),QString(source).replace(QStringLiteral("原来的中文段落。"),QStringLiteral("新的中文段落。")));
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier); QCOMPARE(save(v,source),source);
    select(); QTest::keyClick(&v,Qt::Key_Backspace); commit(v,QStringLiteral("删除后再输入。"));
    changed=v.document()->find(QStringLiteral("删除后再输入。"));QVERIFY(!changed.isNull());
    QCOMPARE(changed.charFormat().font().pixelSize(),16); QCOMPARE(changed.charFormat().fontWeight(),int(QFont::Normal));
  }
  void wholeParagraphKeyboardTypingDoesNotMoveFollowingTable() {
    const QString source="# Heading\n\nOriginal paragraph.\n\n| A | B |\n| --- | --- |\n| one | two |\n";
    DocumentView v; load(v,source);
    auto table=v.document()->find("one"); const qreal top=v.document()->documentLayout()->blockBoundingRect(table.block()).top();
    auto text=v.document()->find("Original paragraph.");v.restoreSelectionState({text.selectionEnd(),text.selectionEnd()});
    QTest::keyClick(&v,Qt::Key_Home,Qt::ShiftModifier);QTest::keyClicks(&v,"Replacement paragraph.");QCoreApplication::processEvents();
    QCOMPARE(v.document()->find("Replacement paragraph.").charFormat().font().pixelSize(),16);
    table=v.document()->find("one");
    QCOMPARE(v.document()->documentLayout()->blockBoundingRect(table.block()).top(),top);
    QCOMPARE(save(v,source),QString(source).replace("Original paragraph.","Replacement paragraph."));
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void replacedChineseParagraphRetainsIndent_data() {
    QTest::addColumn<QString>("leading"); QTest::newRow("automatic")<<QString();QTest::newRow("authored-fullwidth")<<QStringLiteral("　　");
  }
  void replacedChineseParagraphRetainsIndent() {
    QFETCH(QString,leading);const QString old=leading+QStringLiteral("原来的中文段落。");
    const QString replacement=leading+QStringLiteral("替换后的中文长段落，保持正常字号和首行缩进，后续内容自然换行，不向原文加入额外空格。");
    const QString source=QStringLiteral("# 标题\n\n")+old+"\n";DocumentView v;load(v,source);
    auto c=v.document()->find(old);QVERIFY(!c.isNull());const qreal indent=c.blockFormat().textIndent();const qreal height=c.blockFormat().lineHeight();
    v.restoreSelectionState({c.selectionEnd(),c.selectionEnd()});QTest::keyClick(&v,Qt::Key_Home,Qt::ShiftModifier);commit(v,replacement);
    c=v.document()->find(replacement);QVERIFY(!c.isNull());QCOMPARE(c.charFormat().font().pixelSize(),16);
    QCOMPARE(c.blockFormat().textIndent(),indent);QCOMPARE(c.blockFormat().lineHeight(),height);
    QCOMPARE(save(v,source),QString(source).replace(old,replacement));
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void multilineReplacementKeepsBodyStyleAndUndo() {
    const QString source="# Heading\n\nOriginal paragraph.\n\nFollowing paragraph.\n";
    DocumentView v;load(v,source);auto c=v.document()->find("Original paragraph.");
    v.restoreSelectionState({c.selectionEnd(),c.selectionEnd()});QTest::keyClick(&v,Qt::Key_Home,Qt::ShiftModifier);
    commit(v,"First replacement.\nSecond replacement.");
    for(const QString& text:{QString("First replacement."),QString("Second replacement."),QString("Following paragraph.")}) {
      auto f=v.document()->find(text);QVERIFY(!f.isNull());QCOMPARE(f.charFormat().font().pixelSize(),16);QCOMPARE(f.charFormat().fontWeight(),int(QFont::Normal));
    }
    const auto saved=save(v,source);QVERIFY(saved.startsWith("# Heading\n\n"));QVERIFY(saved.contains("First replacement."));QVERIFY(saved.contains("Second replacement."));
    const auto parsed=blocks(saved);int headings=0;for(const auto& b:parsed)headings+=b.toObject().value("type")=="heading";QCOMPARE(headings,1);
    DocumentView reopened;load(reopened,saved);QCOMPARE(save(reopened,saved),saved);
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void warmSelectionAndSearchRemainDistinctAndReadOnly() {
    const QString original = "FIND FIND ordinary text\n";
    DocumentView view; load(view, original);
    auto pixels = [&](QColor colour) {
      const auto image = view.viewport()->grab().toImage(); int count = 0;
      for (int y=0;y<image.height();++y) for(int x=0;x<image.width();++x)
        if(image.pixelColor(x,y)==colour) ++count;
      return count;
    };
    const auto text=view.document()->find("ordinary"); QVERIFY(!text.isNull());
    view.restoreSelectionState({text.selectionStart(),text.selectionEnd()});
    for(auto group:{QPalette::Active,QPalette::Inactive,QPalette::Disabled}) {
      QCOMPARE(view.palette().color(group,QPalette::Highlight),theme::selectionBg());
      QCOMPARE(view.palette().color(group,QPalette::HighlightedText),theme::selectionText());
    }
    QVERIFY(pixels(theme::selectionBg())>50);
    view.clearFocus(); QCoreApplication::processEvents();
    QVERIFY(pixels(theme::selectionBg())>50);
    view.restoreSelectionState({0,0}); view.setSearchQuery("FIND",true);
    QCOMPARE(view.searchMatchCount(),2);
    QVERIFY(pixels(theme::searchCurrentBg())>50);
    QVERIFY(pixels(theme::hit())>50);
    QCOMPARE(save(view,original),original);
    QVERIFY(view.pendingEdits().isEmpty()); QVERIFY(!view.document()->isUndoAvailable());
  }
  void emptyItemSiblingEdit_data() {
    QTest::addColumn<QString>("source");
    QTest::newRow("ordered")<<QString("1. alpha\n2.\n3. gamma\n");
    QTest::newRow("unordered")<<QString("- alpha\n-\n- gamma\n");
    QTest::newRow("ordered-parenthesis")<<QString("7) alpha\n8)\n9) gamma\n");
  }
  void emptyItemSiblingEdit() {
    QFETCH(QString,source); DocumentView v;load(v,source);
    int visible=0;for(auto b=v.document()->begin();b.isValid();b=b.next())if(b.isVisible()&&!b.text().isEmpty())++visible;
    QVERIFY2(visible>=3,qPrintable(visibleText(v)));
    QVERIFY(appendAfter(v,"alpha"));const QString saved=save(v,source);QVERIFY(!saved.isEmpty());
    const auto items=blocks(saved).first().toObject().value("items").toArray();QCOMPARE(items.size(),3);
    QVERIFY(saved.contains("alpha!"));QVERIFY(saved.contains("gamma"));QVERIFY(!saved.contains("&nbsp;"));
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
    QTest::keyClick(&v,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(blocks(save(v,source)).first().toObject().value("items").toArray().size(),3);
    DocumentView reopened;load(reopened,saved);QVERIFY(visibleText(reopened).contains("gamma"));QCOMPARE(save(reopened,saved),saved);
  }
  void emptyItemAcceptsTextAndUndo() {
    const QString source="1. alpha\n2.\n3. gamma\n";DocumentView v;load(v,source);QTextBlock empty;
    for(auto b=v.document()->begin();b.isValid();b=b.next())if(b.isVisible()&&b.text().trimmed()=="2."){empty=b;break;}
    QVERIFY2(empty.isValid(),qPrintable(visibleText(v)));v.restoreSelectionState({empty.position()+empty.length()-1,empty.position()+empty.length()-1});commit(v,QStringLiteral("中文空项"));const QString saved=save(v,source);QVERIFY2(saved.contains(QStringLiteral("2. 中文空项")),qPrintable(saved));QCOMPARE(blocks(saved).first().toObject().value("items").toArray().size(),3);QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void imageAltNeighborEdit_data() {
    QTest::addColumn<QString>("alt");
    QTest::newRow("bold")<<QStringLiteral("前缀 **重要文字** 后缀");
    QTest::newRow("italic")<<QStringLiteral("前缀 *重要文字* 后缀");
    QTest::newRow("strike")<<QStringLiteral("前缀 ~~重要文字~~ 后缀");
    QTest::newRow("code")<<QStringLiteral("前缀 `code * literal` 后缀");
    QTest::newRow("escaped")<<QStringLiteral("前缀 \\*literal\\* \\[label\\] 后缀");
    QTest::newRow("nested")<<QStringLiteral("前缀 **粗体 *斜体*** 后缀");
  }
  void imageAltNeighborEdit() {
    QFETCH(QString,alt);const QString image="!["+alt+"](missing.png)";const QString source="prefix "+image+" tail\n";
    DocumentView v;load(v,source);QVERIFY(appendAfter(v,"tail"));const QString saved=save(v,source);QVERIFY2(saved.contains(image),qPrintable(saved));QVERIFY(saved.contains("tail!"));
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void referenceImageNeighborEdit_data() {
    QTest::addColumn<QString>("image"); QTest::addColumn<QString>("definition");
    QTest::newRow("image-full") << QString("![alt][pic]") << QString("[pic]: missing.png \"title\"");
    QTest::newRow("image-collapsed") << QString("![picture][]") << QString("[picture]: missing.png");
    QTest::newRow("image-shortcut") << QString("![picture]") << QString("[picture]: missing.png");
    QTest::newRow("image-marked-alt") << QString("![**important** alt][pic]") << QString("[pic]: missing.png");
  }
  void referenceImageNeighborEdit() {
    QFETCH(QString,image);QFETCH(QString,definition);const QString source="prefix "+image+" tail\n\n"+definition+"\n";
    QCOMPARE(blocks(source).first().toObject().value("type").toString(),QString("paragraph"));
    DocumentView v;load(v,source);QVERIFY(v.rawSurfaces_.isEmpty());QVERIFY(appendAfter(v,"tail"));const QString saved=save(v,source);
    QVERIFY2(saved.contains(image),qPrintable(saved));QVERIFY(saved.endsWith(definition+"\n"));
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void referenceParagraphEditable_data() {
    QTest::addColumn<QString>("syntax");QTest::addColumn<QString>("definition");
    QTest::newRow("full")<<QStringLiteral("[链接][ref]")<<QString("[ref]: https://example.com/ \"title\"");
    QTest::newRow("collapsed")<<QStringLiteral("[链接][]")<<QStringLiteral("[链接]: https://example.com/ \"title\"");
    QTest::newRow("shortcut")<<QStringLiteral("[链接]")<<QStringLiteral("[链接]: https://example.com/ \"title\"");
    QTest::newRow("marked-label")<<QStringLiteral("[**粗体**和*斜体*][ref]")<<QString("[ref]: https://example.com/ \"title\"");
  }
  void referenceParagraphEditable() {
    QFETCH(QString,syntax);QFETCH(QString,definition);const QString source=QStringLiteral("中文前文 ")+syntax+QStringLiteral(" 结尾。\n\n")+definition+"\n";
    QCOMPARE(blocks(source).first().toObject().value("type").toString(),QString("paragraph"));
    DocumentView v;load(v,source);QVERIFY(v.rawSurfaces_.isEmpty());const auto first=v.document()->find(QStringLiteral("中文前文")).block();QVERIFY(first.isValid());QVERIFY(first.blockFormat().textIndent()>20);
    QVERIFY(appendAfter(v,QStringLiteral("结尾。")));const QString saved=save(v,source);QVERIFY2(saved.contains(syntax),qPrintable(saved));QVERIFY(saved.endsWith(definition+"\n"));
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void adjacentSameUrlReferencesStayDistinct() {
    const QString source="before [one][a][two][b] tail\n\n[a]: https://example.com/\n[b]: https://example.com/\n";DocumentView v;load(v,source);QVERIFY(appendAfter(v,"tail"));const QString saved=save(v,source);QVERIFY2(saved.contains("[one][a][two][b]"),qPrintable(saved));
  }
  void referenceLabelEditKeepsTarget() {
    const QString source="before [label][] tail\n\n[label]: https://example.com/\n";DocumentView v;load(v,source);QVERIFY(v.revealText("label"));commit(v,"changed");const QString saved=save(v,source);QVERIFY2(saved.contains("[changed][label]"),qPrintable(saved));
  }
  void emptyDestinationReferenceKeepsAnchor() {
    const QString source="before [label][r] tail\n\n[r]: <>\n";DocumentView v;load(v,source);QVERIFY(appendAfter(v,"tail"));const QString saved=save(v,source);QVERIFY2(saved.contains("[label][r]"),qPrintable(saved));
  }
  void sameReferenceOccurrencesDoNotMerge() {
    const QString source="before [same][r][same][r] tail\n\n[r]: https://example.com/\n";DocumentView v;load(v,source);QVERIFY(appendAfter(v,"tail"));const QString saved=save(v,source);QVERIFY2(saved.contains("[same][r][same][r]"),qPrintable(saved));
  }
  void nestedReferenceMarksSurviveNeighborEdit_data() {
    QTest::addColumn<QString>("label");QTest::newRow("bold-italic")<<QString("**bold *nested***");QTest::newRow("italic-bold")<<QString("*italic **nested***");QTest::newRow("strike-bold")<<QString("~~strike **nested**~~");
  }
  void nestedReferenceMarksSurviveNeighborEdit() {
    QFETCH(QString,label);const QString source="before ["+label+"][r] tail\n\n[r]: https://example.com/\n";
    auto linkedCharacters=[](const QString& md){QJsonArray chars;for(const auto& value:blocks(md).first().toObject().value("runs").toArray()){const auto run=value.toObject();if(run.value("link").toObject().isEmpty())continue;for(QChar ch:run.value("text").toString())chars.append(QJsonObject{{"text",QString(ch)},{"bold",run.value("bold")},{"italic",run.value("italic")},{"strike",run.value("strike")},{"href",run.value("link").toObject().value("href")}});}return chars;};
    DocumentView v;load(v,source);QVERIFY(appendAfter(v,"tail"));const QString saved=save(v,source);QVERIFY2(linkedCharacters(saved)==linkedCharacters(source),qPrintable(saved));
  }
  void referenceReplacementBoundaries_data() {
    QTest::addColumn<QString>("source");QTest::addColumn<QString>("selected");QTest::addColumn<QString>("expected");
    QTest::newRow("plain-and-link")<<QString("before [label][r] tail\n\n[r]: https://example.com/\n")<<QString("before label")<<QString("replacement tail\n\n[r]: https://example.com/\n");
    QTest::newRow("different-occurrences")<<QString("[one][a][two][b] tail\n\n[a]: https://example.com/\n[b]: https://example.com/\n")<<QString("onetwo")<<QString("replacement tail\n\n[a]: https://example.com/\n[b]: https://example.com/\n");
    QTest::newRow("single-mixed-style")<<QString("before [**bold** plain][r] tail\n\n[r]: https://example.com/\n")<<QString("bold plain")<<QString("before [replacement][r] tail\n\n[r]: https://example.com/\n");
  }
  void referenceReplacementBoundaries() {
    QFETCH(QString,source);QFETCH(QString,selected);QFETCH(QString,expected);DocumentView v;load(v,source);QVERIFY(v.revealText(selected));commit(v,"replacement");QCOMPARE(save(v,source),expected);QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void deletingEmptyItemDoesNotResurrectIt() {
    const QString source="1. alpha\n2.\n3. gamma\n";DocumentView v;load(v,source);QTextBlock empty;
    for(auto b=v.document()->begin();b.isValid();b=b.next())if(b.isVisible()&&b.text().trimmed()=="2."){empty=b;break;}
    QVERIFY(empty.isValid());QVERIFY(empty.next().isValid());v.restoreSelectionState({empty.position(),empty.next().position()});QTest::keyClick(&v,Qt::Key_Delete);const QString saved=save(v,source);
    QVERIFY2(!saved.isEmpty(),qPrintable(saved));QCOMPARE(blocks(saved).first().toObject().value("items").toArray().size(),2);QVERIFY(saved.contains("alpha"));QVERIFY(saved.contains("gamma"));
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);QTest::keyClick(&v,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(save(v,source),saved);
    DocumentView reopened;load(reopened,saved);QCOMPARE(save(reopened,saved),saved);
  }
  void referenceImeCommitAndUndo() {
    const QString source=QStringLiteral("中文 [链接][r] 尾部\n\n[r]: https://example.com/\n");DocumentView v;load(v,source);QVERIFY(v.revealText(QStringLiteral("尾部")));QTest::keyClick(&v,Qt::Key_Right);
    QInputMethodEvent preedit(QStringLiteral("zhong"),{});QApplication::sendEvent(&v,&preedit);QVERIFY(v.isComposing());QCOMPARE(save(v,source),source);commit(v,QStringLiteral("中文"));QVERIFY(!v.isComposing());QVERIFY(save(v,source).contains(QStringLiteral("尾部中文")));QVERIFY(save(v,source).contains(QStringLiteral("[链接][r]")));QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void hiddenRawPreserved_data() {
    QTest::addColumn<QString>("hidden");
    QTest::newRow("definition")<<QString("[ref]: https://example.com/ \"title\"");
    QTest::newRow("comment")<<QString("<!-- private note -->");
    QTest::newRow("multiline-comment")<<QString("<!-- one\n two -->");
  }
  void hiddenRawPreserved() {
    QFETCH(QString,hidden);const QString source="before\n\n"+hidden+"\n\nafter\n";DocumentView v;load(v,source);QVERIFY2(!visibleText(v).contains(hidden),qPrintable(visibleText(v)));QCOMPARE(save(v,source),source);
    QVERIFY(appendAfter(v,"after"));const QString saved=save(v,source);QVERIFY(saved.contains(hidden));QVERIFY(saved.contains("after!"));QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void hiddenRawHasNoLayoutGap() {
    DocumentView v,control;load(v,"before\n\n<!-- hidden -->\n\nafter\n");load(control,"before\n\nafter\n");
    auto gap=[](DocumentView& d){const auto a=d.document()->find("before").block(),b=d.document()->find("after").block();return d.document()->documentLayout()->blockBoundingRect(b).top()-d.document()->documentLayout()->blockBoundingRect(a).bottom();};
    QVERIFY(qAbs(gap(v)-gap(control))<1);
  }
  void hiddenOnlyCanAcceptTextWithoutLoss() {
    const QString source="<!-- retained -->\n";DocumentView v;load(v,source);commit(v,QStringLiteral("正文"));const QString saved=save(v,source);QVERIFY2(saved.contains("<!-- retained -->"),qPrintable(saved));QVERIFY2(saved.contains(QStringLiteral("正文")),qPrintable(saved));QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void unknownRawRemainsAccessible() {
    const QString source="---\ncustom: preserved\n---\n\nbody\n";DocumentView v;load(v,source);QVERIFY(!blocks(source).first().toObject().value("hidden").toBool());QVERIFY(v.revealText("preserved"));QVERIFY(visibleText(v).contains("custom\n"));QVERIFY(visibleText(v).contains("preserved\n"));QCOMPARE(save(v,source),source);
  }
  void frontMatterEditsInPlaceOnItsTable_data() {
    QTest::addColumn<QString>("source");
    QTest::newRow("lf")<<QString("---\nname: demo-skill\ndescription: Metadata the reader edits right on the rendered table, long enough that the value cell wraps onto a second line.\nlicense: \"MIT\"\n---\n\n# Title\n\nbody text\n");
    QTest::newRow("crlf-bom")<<(QString(QChar(0xFEFF))+"---\r\nname: demo-skill\r\ndescription: kept\r\n---\r\n\r\nbody text\r\n");
  }
  void frontMatterEditsInPlaceOnItsTable() {
    QFETCH(QString,source);
    DocumentView v;test_helpers::loadDocument(v,source,{},QSize(820,700));v.relayout();QApplication::processEvents();
    QVERIFY(blocks(source).first().toObject().value("frontMatter").toBool());
    for(const auto& item:bridge::planFor(source).value("plan").toObject().value("outline").toArray())
      QVERIFY2(!item.toObject().value("text").toString().contains("name"),qPrintable(item.toObject().value("text").toString()));
    // Reading view: GitHub's look, a key/value table with bold keys. No `---`,
    // no `key: value` source lines, no code surface, no preview to swap with.
    for(auto b=v.document()->begin();b.isValid();b=b.next())
      if(b.isVisible())QVERIFY2(!b.text().startsWith("---")&&!b.text().contains("name:")&&!b.text().contains("description:"),qPrintable(b.text()));
    QVERIFY(v.rawSurfaces_.isEmpty());QVERIFY(v.codeBoxes_.isEmpty());
    QCOMPARE(v.tableBoxes_.size(),1);QVERIFY(!v.tableBoxes_.first().header);
    QVERIFY(v.tableBoxes_.first().rect.width()>=v.contentWidth()-1);
    QTextTable* table=v.tableRefs_.first().table;QVERIFY(table);
    const int rows=source.contains("license")?3:2;QCOMPARE(table->rows(),rows);QCOMPARE(table->columns(),2);
    auto cell=[&](int row,int column){return table->cellAt(row,column).lastCursorPosition().block();};
    auto fontAt=[](const QTextBlock& b){return b.begin().fragment().charFormat().font();};
    QCOMPARE(v.cursor_.block(),cell(0,0));  // the caret starts in the table, never in its unsaved anchor
    QCOMPARE(cell(0,0).text(),QString("name"));QCOMPARE(cell(0,1).text(),QString("demo-skill"));QCOMPARE(cell(1,0).text(),QString("description"));
    if(rows==3){QCOMPARE(cell(2,0).text(),QString("license"));QCOMPARE(cell(2,1).text(),QString("MIT"));
      QVERIFY(cell(1,1).layout()->lineCount()>1);}  // a long value wraps in its cell
    QVERIFY(fontAt(cell(0,0)).weight()>=QFont::DemiBold);QCOMPARE(fontAt(cell(0,1)).weight(),int(QFont::Normal));
    QCOMPARE(fontAt(cell(0,1)).pixelSize(),fontAt(v.document()->find("body text").block()).pixelSize());
    const QString description=cell(1,1).text();
    const QRectF tableBefore=v.tableBoxes_.first().rect;const QString shown=visibleText(v);
    const QRectF valueBefore=v.document()->documentLayout()->blockBoundingRect(cell(0,1));
    auto unchanged=[&]{
      v.relayout();QVERIFY(v.rawSurfaces_.isEmpty());QVERIFY(v.codeBoxes_.isEmpty());QCOMPARE(v.tableBoxes_.size(),1);
      QCOMPARE(v.tableBoxes_.first().rect.topLeft(),tableBefore.topLeft());QCOMPARE(v.tableBoxes_.first().rect.width(),tableBefore.width());
      QCOMPARE(v.document()->documentLayout()->blockBoundingRect(cell(0,1)).topLeft(),valueBefore.topLeft());
      QCOMPARE(table->rows(),rows);
    };
    // Clicking a cell puts the caret exactly where clicked.
    auto click=[&](const QTextBlock& block,int offset){
      const QRectF rect=v.document()->documentLayout()->blockBoundingRect(block);
      const QTextLine line=block.layout()->lineForTextPosition(offset);
      const QPoint point(qRound(rect.left()+line.cursorToX(offset)+v.contentLeft()+1),qRound(rect.top()+line.y()+line.height()/2+v.topPadding()-v.scrollValue()));
      QTest::mouseClick(v.viewport(),Qt::LeftButton,Qt::NoModifier,point);QApplication::processEvents();
      QCOMPARE(v.cursor_.position(),block.position()+offset);
    };
    click(cell(0,1),5);unchanged();QCOMPARE(visibleText(v),shown);
    // One character in the name value, one in the description value and one in
    // a key change exactly those characters of the saved file.
    QTest::keyClicks(&v,"X");QApplication::processEvents();
    click(cell(1,1),2);QTest::keyClicks(&v,"Y");QApplication::processEvents();
    click(cell(0,0),2);QTest::keyClicks(&v,"Z");QApplication::processEvents();
    QString expected=source;expected.insert(source.indexOf("demo-")+5,QLatin1Char('X'));
    expected.insert(expected.indexOf("description: ")+15,QLatin1Char('Y'));
    expected.insert(expected.indexOf("name: ")+2,QLatin1Char('Z'));
    QCOMPARE(save(v,source),expected);unchanged();
    QVERIFY(fontAt(cell(0,0)).weight()>=QFont::DemiBold);QCOMPARE(fontAt(cell(0,1)).weight(),int(QFont::Normal));
    // Inline marks do not apply to source text.
    QTest::keyClick(&v,Qt::Key_B,Qt::ControlModifier);QTest::keyClicks(&v,"");QCOMPARE(save(v,source),expected);
    // Return never splits a YAML line: it moves to the next row's value, and
    // from the last row into the body. Tab never adds a row.
    const int blockCount=v.document()->blockCount();
    click(cell(0,1),1);QTest::keyClick(&v,Qt::Key_Return);
    QCOMPARE(v.cursor_.block(),cell(1,1));QCOMPARE(v.cursor_.position(),cell(1,1).position()+cell(1,1).length()-1);
    v.cursor_=QTextCursor(cell(rows-1,1));QTest::keyClick(&v,Qt::Key_Return);
    QVERIFY(!v.cursor_.blockFormat().hasProperty(QTextFormat::UserProperty+24));
    v.cursor_=QTextCursor(cell(rows-1,1));QTest::keyClick(&v,Qt::Key_Tab);QCOMPARE(v.cursor_.block(),cell(rows-1,1));
    QCOMPARE(v.document()->blockCount(),blockCount);QCOMPARE(save(v,source),expected);unchanged();
    // Undo restores the file byte for byte.
    for(int i=0;i<3;++i)QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);
    QCOMPARE(save(v,source),source);QCOMPARE(cell(0,0).text(),QString("name"));QCOMPARE(cell(1,1).text(),description);unchanged();
  }
  void frontMatterOutsideKeyValueStaysSourceLines() {
    const QString source="---\ntags:\n  - one\n---\n\nbody text\n";
    DocumentView v;test_helpers::loadDocument(v,source,{},QSize(820,700));v.relayout();
    QVERIFY(v.tableBoxes_.isEmpty());QVERIFY(v.rawSurfaces_.isEmpty());
    const QTextCursor found=v.document()->find("tags:");QVERIFY(!found.isNull());QVERIFY(found.block().isVisible());
    v.cursor_.setPosition(found.selectionStart()+4);QTest::keyClicks(&v,"X");
    QCOMPARE(save(v,source),QString(source).insert(source.indexOf("tags")+4,QLatin1Char('X')));
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void frontMatterTableNeverLocksTheDocument() {
    const QString source="---\ntitle: Demo\nauthor: Ann\n---\n\n# Heading\n\nbody text\n";
    const QString typed=QString(source).replace("title:","Qtitle:");
    auto open=[&](DocumentView& v){test_helpers::loadDocument(v,source,{},QSize(820,700));v.relayout();QApplication::processEvents();};
    auto firstCell=[](DocumentView& v){return v.tableRefs_.first().table->cellAt(0,0).lastCursorPosition().block();};
    auto undoAll=[&](DocumentView& v){for(int i=0;i<8&&save(v,source)!=source;++i)QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);};
    // At (0,0), Left and Up keep the caret in the first cell, where typing saves.
    for(const Qt::Key key:{Qt::Key_Left,Qt::Key_Up}){
      DocumentView v;open(v);QCOMPARE(v.tableRefs_.size(),1);
      QCOMPARE(v.cursor_.position(),firstCell(v).position());
      for(int i=0;i<3;++i){QTest::keyClick(&v,key);QCOMPARE(v.cursor_.block(),firstCell(v));QCOMPARE(v.cursor_.position(),firstCell(v).position());}
      QTest::keyClicks(&v,"Q");QCOMPARE(save(v,source),typed);undoAll(v);
    }
    // Ctrl+Home from the body lands in the first cell, never in the table's anchor.
    {
      DocumentView v;open(v);QVERIFY(v.revealText("body text"));
      QTest::keyClick(&v,Qt::Key_Home,Qt::ControlModifier);
      QCOMPARE(v.cursor_.block(),firstCell(v));QCOMPARE(v.cursor_.position(),firstCell(v).position());
      QVERIFY(v.blockEditable(v.cursor_.block()));
      QTest::keyClicks(&v,"Q");QCOMPARE(save(v,source),typed);undoAll(v);
    }
    // Ctrl+A then Backspace, or Ctrl+A then typing, leaves one editable paragraph that saves.
    for(const bool backspace:{true,false}){
      DocumentView v;open(v);
      QTest::keyClick(&v,Qt::Key_A,Qt::ControlModifier);QVERIFY(v.cursor_.hasSelection());
      QVERIFY(v.cursor_.selectionStart()<=firstCell(v).position());
      if(backspace){QTest::keyClick(&v,Qt::Key_Backspace);QVERIFY(!v.cursor_.hasSelection());QVERIFY(v.blockEditable(v.cursor_.block()));}
      QTest::keyClicks(&v,"fresh start");
      QVERIFY(v.blockEditable(v.cursor_.block()));
      QString saved=save(v,source);QCOMPARE(saved.trimmed(),QString("fresh start"));
      const auto planned=blocks(saved);QCOMPARE(planned.size(),1);QCOMPARE(planned.first().toObject().value("type").toString(),QString("paragraph"));
      QTest::keyClick(&v,Qt::Key_Home,Qt::ControlModifier);QTest::keyClicks(&v,"X");
      QCOMPARE(save(v,source).trimmed(),QString("Xfresh start"));
      QTest::keyClick(&v,Qt::Key_A,Qt::ControlModifier);QTest::keyClick(&v,Qt::Key_Backspace);QTest::keyClicks(&v,"again");
      QCOMPARE(save(v,source).trimmed(),QString("again"));
      undoAll(v);v.relayout();QCOMPARE(v.tableRefs_.size(),1);QCOMPARE(v.tableRefs_.first().table->rows(),2);
    }
  }
  void frontMatterTypedTextSavesAsValidYaml_data() {
    QTest::addColumn<QString>("line");QTest::addColumn<int>("column");QTest::addColumn<int>("mode");
    QTest::addColumn<QString>("typed");QTest::addColumn<QString>("expectedLine");QTest::addColumn<QString>("shown");
    enum { Append, Replace, Prepend };
    // Harmless edits keep the authored quotes and spacing byte for byte.
    QTest::newRow("double-plain-char")<<QString("title:  \"Quoted\"  ")<<1<<int(Append)<<QString("X")<<QString("title:  \"QuotedX\"  ")<<QString("QuotedX");
    QTest::newRow("single-plain-char")<<QString("note: 'single'")<<1<<int(Append)<<QString(" x")<<QString("note: 'single x'")<<QString("single x");
    QTest::newRow("plain-backslash")<<QString("path: C")<<1<<int(Append)<<QString(":\\dir")<<QString("path: C:\\dir")<<QString("C:\\dir");
    QTest::newRow("plain-negative")<<QString("offset: 5")<<1<<int(Replace)<<QString("-6")<<QString("offset: -6")<<QString("-6");
    // Quotes and backslashes inside quoted values are escaped in the line's own style.
    QTest::newRow("double-quote-backslash")<<QString("title: \"Quoted\"")<<1<<int(Append)<<QString(" say \"hi\" \\o/")<<QString("title: \"Quoted say \\\"hi\\\" \\\\o/\"")<<QString("Quoted say \"hi\" \\o/");
    QTest::newRow("single-apostrophe")<<QString("note: 'single'")<<1<<int(Append)<<QString(" it's")<<QString("note: 'single it''s'")<<QString("single it's");
    // Plain values that YAML would read differently become double quoted.
    QTest::newRow("plain-comment")<<QString("plain: value")<<1<<int(Append)<<QString(" # comment")<<QString("plain: \"value # comment\"")<<QString("value # comment");
    QTest::newRow("plain-tab-comment")<<QString("plain: value")<<1<<int(Append)<<QString("\t#c")<<QString("plain: \"value\t#c\"")<<QString("value\t#c");
    QTest::newRow("plain-mapping")<<QString("plain: value")<<1<<int(Append)<<QString(": more")<<QString("plain: \"value: more\"")<<QString("value: more");
    QTest::newRow("plain-trailing-colon")<<QString("plain: value")<<1<<int(Append)<<QString(":")<<QString("plain: \"value:\"")<<QString("value:");
    QTest::newRow("bare-mapping")<<QString("bare:")<<1<<int(Append)<<QString("a: b")<<QString("bare: \"a: b\"")<<QString("a: b");
    QTest::newRow("plain-list-start")<<QString("plain: value")<<1<<int(Replace)<<QString("- item")<<QString("plain: \"- item\"")<<QString("- item");
    QTest::newRow("plain-flow-start")<<QString("plain: value")<<1<<int(Replace)<<QString("[x]")<<QString("plain: \"[x]\"")<<QString("[x]");
    QTest::newRow("plain-quote-start")<<QString("plain: value")<<1<<int(Replace)<<QString("\"q\" \\")<<QString("plain: \"\\\"q\\\" \\\\\"")<<QString("\"q\" \\");
    QTest::newRow("plain-at-start")<<QString("plain: value")<<1<<int(Prepend)<<QString("@")<<QString("plain: \"@value\"")<<QString("@value");
    // Keys never save as an empty, cut short or commented key: they are quoted.
    QTest::newRow("key-empty")<<QString("title: value")<<0<<int(Replace)<<QString()<<QString("\"\": value")<<QString();
    QTest::newRow("key-colon")<<QString("title: value")<<0<<int(Append)<<QString(": x")<<QString("\"title: x\": value")<<QString("title: x");
    QTest::newRow("key-trailing-colon")<<QString("title: value")<<0<<int(Append)<<QString(":")<<QString("\"title:\": value")<<QString("title:");
    QTest::newRow("key-leading-space")<<QString("title: value")<<0<<int(Prepend)<<QString(" ")<<QString("\" title\": value")<<QString(" title");
    QTest::newRow("key-comment")<<QString("title: value")<<0<<int(Append)<<QString(" #c")<<QString("\"title #c\": value")<<QString("title #c");
    QTest::newRow("key-quoted-stays")<<QString("\"my key\": value")<<0<<int(Append)<<QString("\"")<<QString("\"my key\\\"\": value")<<QString("my key\"");
  }
  void frontMatterTypedTextSavesAsValidYaml() {
    QFETCH(QString,line);QFETCH(int,column);QFETCH(int,mode);QFETCH(QString,typed);QFETCH(QString,expectedLine);QFETCH(QString,shown);
    const QString source="---\n"+line+"\nnext: kept\n---\n\nbody\n";
    DocumentView v;test_helpers::loadDocument(v,source,{},QSize(820,700));v.relayout();
    QCOMPARE(v.tableRefs_.size(),1);QCOMPARE(v.tableRefs_.first().table->rows(),2);
    const QTextBlock cell=v.tableRefs_.first().table->cellAt(0,column).lastCursorPosition().block();
    QTextCursor caret(cell);
    if(mode==0)caret.setPosition(cell.position()+cell.length()-1);
    if(mode==1)caret.setPosition(cell.position()+cell.length()-1,QTextCursor::KeepAnchor);
    v.cursor_=caret;
    if(typed.isEmpty())QTest::keyClick(&v,Qt::Key_Backspace);else commit(v,typed);
    const QString saved=save(v,source);
    QCOMPARE(saved,"---\n"+expectedLine+"\nnext: kept\n---\n\nbody\n");
    // The saved line reads back as what was typed, still as a table row, and
    // saving the reopened table again changes only what is typed there.
    QVERIFY(blocks(saved).first().toObject().value("frontMatter").toBool());
    DocumentView reopened;test_helpers::loadDocument(reopened,saved,{},QSize(820,700));reopened.relayout();
    QCOMPARE(reopened.tableRefs_.size(),1);QTextTable* again=reopened.tableRefs_.first().table;QCOMPARE(again->rows(),2);
    QCOMPARE(again->cellAt(0,column).lastCursorPosition().block().text(),shown);
    reopened.cursor_=again->cellAt(1,1).lastCursorPosition();commit(reopened,"Z");
    QCOMPARE(save(reopened,saved),QString(saved).replace("next: kept","next: keptZ"));
    // Undo restores the file byte for byte.
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void frontMatterCellsKeepOneLineThroughReplaceAndDeletes() {
    const QString source="---\ntitle: alpha one\nsummary: alpha two\n---\n\nbody text\n";
    auto rowsOf=[](DocumentView& v){v.relayout();return v.tableRefs_.isEmpty()?-1:v.tableRefs_.first().table->rows();};
    {
      // Find and replace: a line break in the replacement becomes a space in a cell.
      DocumentView v;load(v,source);const int blockCount=v.document()->blockCount();
      v.setSearchQuery("alpha",true);
      QVERIFY(v.replaceCurrent("new\nline"));
      QCOMPARE(save(v,source),QString(source).replace("title: alpha one","title: new line one"));
      QCOMPARE(v.replaceAll("x\r\ny"),1);
      const QString saved=save(v,source);
      QCOMPARE(saved,QString("---\ntitle: new line one\nsummary: x y two\n---\n\nbody text\n"));
      QCOMPARE(rowsOf(v),2);QCOMPARE(v.document()->blockCount(),blockCount);
      DocumentView reopened;load(reopened,saved);QCOMPARE(rowsOf(reopened),2);
      QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
    }
    {
      DocumentView v;load(v,source);QTextTable* table=v.tableRefs_.first().table;
      auto cell=[&](int r,int c){return table->cellAt(r,c).lastCursorPosition().block();};
      auto end=[&](int r,int c){return table->cellAt(r,c).lastCursorPosition();};
      const int blockCount=v.document()->blockCount();
      // Backspace at a cell's start and Delete at its end never join cells.
      v.cursor_=QTextCursor(cell(1,1));QTest::keyClick(&v,Qt::Key_Backspace);
      v.cursor_=QTextCursor(cell(1,0));QTest::keyClick(&v,Qt::Key_Backspace);
      v.cursor_=QTextCursor(cell(0,0));QTest::keyClick(&v,Qt::Key_Backspace);
      v.cursor_=end(1,0);QTest::keyClick(&v,Qt::Key_Delete);
      v.cursor_=end(0,1);QTest::keyClick(&v,Qt::Key_Delete);
      v.cursor_=end(1,1);QTest::keyClick(&v,Qt::Key_Delete);
      v.cursor_=QTextCursor(cell(1,1));QTest::keyClick(&v,Qt::Key_Backspace,Qt::ControlModifier);
      v.cursor_=end(0,1);QTest::keyClick(&v,Qt::Key_Delete,Qt::ControlModifier);
      QCOMPARE(save(v,source),source);QCOMPARE(v.document()->blockCount(),blockCount);QCOMPARE(rowsOf(v),2);
      table=v.tableRefs_.first().table;
      // A selection across cells, or from a cell into the body, is neither
      // deleted nor typed over.
      QTextCursor across(cell(0,1));across.setPosition(cell(1,1).position()+3,QTextCursor::KeepAnchor);
      QTextCursor intoBody(cell(1,1));intoBody.setPosition(v.document()->find("body").selectionEnd(),QTextCursor::KeepAnchor);
      QTextCursor fromBody(v.document()->find("body").block());fromBody.setPosition(cell(1,0).position()+2,QTextCursor::KeepAnchor);
      for(const QTextCursor& selection:{across,intoBody,fromBody}){
        v.cursor_=selection;QTest::keyClick(&v,Qt::Key_Backspace);QCOMPARE(save(v,source),source);
        v.cursor_=selection;QTest::keyClick(&v,Qt::Key_Delete);QCOMPARE(save(v,source),source);
        v.cursor_=selection;commit(v,"typed");QCOMPARE(save(v,source),source);
        QCOMPARE(v.document()->blockCount(),blockCount);QCOMPARE(rowsOf(v),2);table=v.tableRefs_.first().table;
      }
      // Inside one cell a selection is still deleted normally.
      QTextCursor inside(cell(0,1));inside.setPosition(cell(0,1).position()+6,QTextCursor::KeepAnchor);
      v.cursor_=inside;QTest::keyClick(&v,Qt::Key_Backspace);
      QCOMPARE(save(v,source),QString(source).replace("title: alpha one","title: one"));QCOMPARE(rowsOf(v),2);
      QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
    }
  }
  void frontMatterKeyColumnFitsNarrowWindows() {
    const QString source="---\nshort: one\nan_unusually_long_front_matter_key_that_keeps_going: a value long enough to wrap in a narrow column\n---\n\nbody text\n";
    auto keyWidth=[](DocumentView& view){return view.tableRefs_.first().table->format().columnWidthConstraints().first().rawValue();};
    auto check=[&](DocumentView& view){
      view.relayout();
      QCOMPARE(view.tableRefs_.size(),1);QCOMPARE(view.tableBoxes_.size(),1);
      const auto constraints=view.tableRefs_.first().table->format().columnWidthConstraints();
      QCOMPARE(constraints.size(),2);QCOMPARE(constraints.first().type(),QTextLength::FixedLength);
      const qreal width=view.contentWidth();
      QVERIFY2(keyWidth(view)>0&&keyWidth(view)<=qMax(width*0.4,qMin(96.0,width*0.5))+0.5,qPrintable(QString("%1 of %2").arg(keyWidth(view)).arg(width)));
      const auto& box=view.tableBoxes_.first();
      QVERIFY2(box.rect.width()<=width+1,qPrintable(QString("table %1 > column %2").arg(box.rect.width()).arg(width)));
      QCOMPARE(box.columns.size(),3);
      for(int i=1;i<box.columns.size();++i)QVERIFY(box.columns.at(i)>=box.columns.at(i-1));
      QVERIFY(box.columns.first()>=box.rect.left()-0.5);QVERIFY(box.columns.last()<=box.rect.right()+0.5);
      QVERIFY2(box.columns.at(2)-box.columns.at(1)>0,qPrintable(QString::number(box.columns.at(2)-box.columns.at(1))));
      for(const QLineF& line:box.grid){
        QVERIFY(qMin(line.x1(),line.x2())>=box.rect.left()-0.5);QVERIFY(qMax(line.x1(),line.x2())<=box.rect.right()+0.5);
      }
      QTextTable* table=view.tableRefs_.first().table;
      for(int row=0;row<table->rows();++row){
        const QRectF value=view.document()->documentLayout()->blockBoundingRect(table->cellAt(row,1).lastCursorPosition().block());
        QVERIFY2(value.width()>0&&value.right()<=box.rect.right()+11,qPrintable(QString("row %1: %2..%3 in %4").arg(row).arg(value.left()).arg(value.right()).arg(box.rect.right())));
      }
    };
    DocumentView v;test_helpers::loadDocument(v,source,{},QSize(820,700));v.relayout();QApplication::processEvents();
    check(v);const qreal wide=keyWidth(v);
    // Narrower windows and a narrower reading width shrink the key column.
    v.resize(QSize(360,700));QApplication::processEvents();check(v);
    QVERIFY2(keyWidth(v)<wide,qPrintable(QString("%1 vs %2").arg(keyWidth(v)).arg(wide)));
    v.resize(QSize(220,700));QApplication::processEvents();check(v);
    v.resize(QSize(820,700));QApplication::processEvents();check(v);QCOMPARE(keyWidth(v),wide);
    const int reading=theme::documentMaxWidth();
    theme::setDocumentMaxWidth(480);v.relayout();check(v);QVERIFY(keyWidth(v)<wide);
    theme::setDocumentMaxWidth(reading);v.relayout();check(v);QCOMPARE(keyWidth(v),wide);
    QCOMPARE(save(v,source),source);
    // A key typed longer in place widens the column at once; Undo puts both back.
    const QString small="---\na: one\nb: two\n---\n\nbody text\n";
    DocumentView w;test_helpers::loadDocument(w,small,{},QSize(820,700));w.relayout();QApplication::processEvents();
    check(w);const qreal before=keyWidth(w);
    w.cursor_=w.tableRefs_.first().table->cellAt(0,0).lastCursorPosition();commit(w,"_much_longer_key_name");QApplication::processEvents();
    QVERIFY2(keyWidth(w)>before,qPrintable(QString("%1 vs %2").arg(keyWidth(w)).arg(before)));check(w);
    QTest::keyClick(&w,Qt::Key_Z,Qt::ControlModifier);QApplication::processEvents();check(w);
    QCOMPARE(save(w,small),small);QCOMPARE(keyWidth(w),before);
  }
  void nestedQuoteEnterKeepsAncestorOrder_data() {
    QTest::addColumn<QString>("source");
    QTest::newRow("list-quote")<<QString("- > quote\n");
    QTest::newRow("quote-list")<<QString("> - quote\n");
    QTest::newRow("list-double-quote")<<QString("- > > quote\n");
    QTest::newRow("quote-list-quote")<<QString("> - > quote\n");
  }
  void nestedQuoteEnterKeepsAncestorOrder() {
    QFETCH(QString,source);
    auto path=[](QJsonObject node){QStringList chain;for(int i=0;i<12;++i){const QString type=node.value("type").toString();chain.append(type);if(type=="quote"){node=node.value("blocks").toArray().first().toObject();}else if(type=="list"){node=node.value("items").toArray().first().toArray().first().toObject();}else break;}return chain;};
    DocumentView v;load(v,source);QVERIFY(v.revealText("quote"));QTest::keyClick(&v,Qt::Key_Right);QTest::keyClick(&v,Qt::Key_Return);commit(v,"next");const QString saved=save(v,source);QVERIFY2(saved.contains("quote")&&saved.contains("next"),qPrintable(saved));
    QCOMPARE(path(blocks(saved).first().toObject()),path(blocks(source).first().toObject()));
    for(int i=0;i<4&&save(v,source)!=source&&v.document()->isUndoAvailable();++i)QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void deepQuoteStructureChangesAreSafelyDeferred_data() {
    QTest::addColumn<QString>("action");for(const auto& action:QStringList{"enter","heading","list","quote","indent","multiline-paste","cross-block-delete"})QTest::newRow(qPrintable(action))<<action;
  }
  void deepQuoteStructureChangesAreSafelyDeferred() {
    QFETCH(QString,action);const QString source="- > > - [ ] task\n\nafter\n";DocumentView v;load(v,source);QVERIFY(v.revealText("task"));
    if(action=="cross-block-delete"){const auto a=v.document()->find("task"),b=v.document()->find("after");v.restoreSelectionState({a.selectionStart(),b.selectionEnd()});QTest::keyClick(&v,Qt::Key_Delete);}
    else if(action=="heading")QTest::keyClick(&v,Qt::Key_1,Qt::ControlModifier|Qt::AltModifier);
    else if(action=="list")QTest::keyClick(&v,Qt::Key_7,Qt::ControlModifier|Qt::ShiftModifier);
    else if(action=="quote")QTest::keyClick(&v,Qt::Key_B,Qt::ControlModifier|Qt::ShiftModifier);
    else {QTest::keyClick(&v,Qt::Key_Right);if(action=="enter")QTest::keyClick(&v,Qt::Key_Return);else if(action=="indent")QTest::keyClick(&v,Qt::Key_Tab);else {QApplication::clipboard()->setText("first\nsecond");QTest::keyClick(&v,Qt::Key_V,Qt::ControlModifier);}}
    QCOMPARE(save(v,source),source);QVERIFY(!QToolTip::text().isEmpty());QToolTip::hideText();
    QVERIFY(appendAfter(v,"task"));QVERIFY(save(v,source).contains("task!"));
  }
  void closeReleasesReferenceFingerprints() {
    DocumentView v;load(v,"[label][r]\n\n[r]: https://example.com/\n");QVERIFY(!v.originalReferenceFingerprints_.isEmpty());v.setEmptyState();QVERIFY(v.originalReferenceFingerprints_.isEmpty());QVERIFY(v.pendingEdits().isEmpty());
  }
  void referenceFormattingEditDoesNotReuseOriginalSource() {
    const QString source="before [label][r] tail\n\n[r]: https://example.com/\n";DocumentView v;load(v,source);QVERIFY(v.revealText("label"));QTest::keyClick(&v,Qt::Key_B,Qt::ControlModifier);QVERIFY2(save(v,source).contains("[**label**][r]"),qPrintable(save(v,source)));QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void deepQuoteTaskDirectEditRemainsStructured() {
    const QString source="- > > - [ ] task\n";DocumentView v;load(v,source);QVERIFY(appendAfter(v,"task"));
    const QString saved=save(v,source);QVERIFY2(saved.contains("task!"),qPrintable(saved));
    auto original=blocks(source).first().toObject(),actual=blocks(saved).first().toObject();
    for(int i=0;i<8;++i){QCOMPARE(actual.value("type"),original.value("type"));const QString type=original.value("type").toString();if(type=="quote"){actual=actual.value("blocks").toArray().first().toObject();original=original.value("blocks").toArray().first().toObject();}else if(type=="list"){actual=actual.value("items").toArray().first().toArray().first().toObject();original=original.value("items").toArray().first().toArray().first().toObject();}else break;}
    QTest::keyClick(&v,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(save(v,source),source);
  }
  void nestedQuoteBarsRespectAncestorOrder_data() {
    QTest::addColumn<QString>("source");QTest::addColumn<qreal>("base");
    QTest::newRow("quote-then-list")<<QString("> outer\n>\n> > inner\n> >\n> > - [ ] task\n> > - [x] done\n>\n> end\n")<<qreal(0);
    QTest::newRow("list-then-quote")<<QString("- > outer\n  >\n  > > inner\n  > >\n  > > - [ ] task\n  > > - [x] done\n")<<qreal(24);
  }
  void nestedQuoteBarsRespectAncestorOrder() {
    QFETCH(QString,source);QFETCH(qreal,base);DocumentView v;load(v,source);const auto xs=quoteXs(v);QCOMPARE(xs.size(),2);QVERIFY2(qAbs(xs.at(0)-base)<0.1,qPrintable(QString::number(xs.at(0))));QVERIFY(qAbs(xs.at(1)-(base+18))<0.1);QCOMPARE(save(v,source),source);
  }
  // #49: GitHub alerts. The marker stays text and saves as written, also after
  // an edit; the quote rule and the marker take the callout's colour.
  void calloutsColourTheirRuleAndKeepTheirMarker() {
    const QString source = "> [!WARNING]\n> Mind the gap.\n\nBetween.\n\n> Plain quote.\n\n"
                           "> [!tip] Title\n> Text.\n\n> [!FOO]\n> Not a callout.\n";
    DocumentView v; load(v, source);
    QList<int> kinds; for (const auto& bar : v.quoteBars_) kinds.append(bar.callout);
    QCOMPARE(kinds, (QList<int>{4, 0, 2, 0}));
    QVERIFY(calloutLabelled(v, "[!WARNING]", 10, 4));
    QCOMPARE(save(v, source), source);
    QVERIFY(appendAfter(v, "Mind the gap."));
    QCOMPARE(save(v, source), QString(source).replace("Mind the gap.", "Mind the gap.!"));
  }
  static QList<int> calloutKinds(DocumentView& v) {
    QList<int> kinds; for (const auto& bar : v.quoteBars_) kinds.append(bar.callout); return kinds;
  }
  // Whether the line starting at the marker shows a title in the callout's colour.
  static bool calloutLabelled(DocumentView& v, const QString& text, int length, int kind) {
    const QTextBlock block = v.document()->find(text).block();
    bool coloured = false;
    for (const auto& range : block.layout()->formats())
      coloured |= range.start < length && range.length > 0 && range.format.fontWeight() == QFont::DemiBold &&
                  range.format.foreground().color() == theme::callout(kind);
    return coloured;
  }
  // The first line of a block as drawn: hidden characters dropped, capitals applied.
  static QString shownFirstLine(const QTextBlock& block) {
    const QString text = block.text().section(QChar(0x2028), 0, 0);
    QString shown;
    for (int i = 0; i < text.size(); ++i) {
      bool hidden = false; QFont::Capitalization caps = QFont::MixedCase;
      for (const auto& range : block.layout()->formats()) {
        if (i < range.start || i >= range.start + range.length) continue;
        if (range.format.hasProperty(QTextFormat::ForegroundBrush) && range.format.foreground().color() == Qt::transparent) hidden = true;
        if (range.format.hasProperty(QTextFormat::FontCapitalization)) caps = range.format.fontCapitalization();
      }
      if (hidden) continue;
      shown += caps == QFont::AllUppercase ? text.at(i).toUpper() : caps == QFont::AllLowercase ? text.at(i).toLower() : text.at(i);
    }
    return shown;
  }
  static bool muted(const QTextBlock& block, const QString& text) {
    const int at = int(block.text().indexOf(text));
    for (const auto& range : block.layout()->formats())
      if (range.start <= at && at < range.start + range.length && range.format.foreground().color() == theme::muted()) return true;
    return false;
  }
  // Obsidian's look: the marker gives way to an icon and a title (the type's
  // name, or the text after it), the box is tinted, and the callout's text is
  // not a quote's grey. With the caret on its first line the marker shows as typed.
  void calloutsShowIconAndTitle() {
    const QString source = "> [!NOTE]\n> Body text.\n>\n> Second.\n\n> [!tip]- My *own* title\n> Text.\n\n"
                           "> Plain quote.\n\nAfter.\n";
    DocumentView v; load(v, source);
    const QTextBlock note = v.document()->find("[!NOTE]").block();
    const QTextBlock tip = v.document()->find("[!tip]").block();
    const QTextBlock after = v.document()->find("After.").block();
    // The caret opens at the start, on the first callout's marker.
    QCoreApplication::processEvents();
    QVERIFY(v.hasFocus());
    QCOMPARE(shownFirstLine(note), QString("[!NOTE]"));
    v.cursor_ = QTextCursor(after); v.ensureCaretVisible(); QCoreApplication::processEvents();
    QCOMPARE(shownFirstLine(note), QString("Note"));
    QCOMPARE(shownFirstLine(tip), QString("My own title"));
    QVERIFY(!muted(note, "Body text."));
    QVERIFY(!muted(v.document()->find("Second.").block(), "Second."));
    QVERIFY(muted(v.document()->find("Plain quote.").block(), "Plain quote."));
    QCOMPARE(calloutKinds(v), (QList<int>{1, 2, 0}));
    for (int i = 0; i < 2; ++i) {
      const auto& bar = v.quoteBars_.at(i);
      QVERIFY(!bar.revealed);
      QVERIFY(!bar.icon.isNull());
      const QRectF box = v.calloutBox(bar);
      QVERIFY(qAbs(box.right() - v.contentWidth()) < 0.5);
      QVERIFY(box.top() < bar.icon.top() && bar.icon.bottom() < box.bottom());
    }
    // The title starts after the icon, not under it.
    const QTextLine line = note.layout()->lineAt(0);
    const qreal titleX = note.layout()->position().x() + line.cursorToX(2);
    QVERIFY2(titleX >= v.quoteBars_.first().icon.right() + 4, qPrintable(QString::number(titleX)));

    v.cursor_ = QTextCursor(note); v.ensureCaretVisible(); QCoreApplication::processEvents();
    QCOMPARE(shownFirstLine(note), QString("[!NOTE]"));
    QVERIFY(calloutLabelled(v, "[!NOTE]", 7, 1));
    QVERIFY(v.quoteBars_.first().revealed);
    QCOMPARE(shownFirstLine(tip), QString("My own title"));
    v.cursor_ = QTextCursor(after); v.ensureCaretVisible(); QCoreApplication::processEvents();
    QCOMPARE(shownFirstLine(note), QString("Note"));
    QVERIFY(!v.quoteBars_.first().revealed);
    QCOMPARE(save(v, source), source);
  }
  // A callout's paragraphs, lists and nested quotes all share its one coloured
  // rule; a later paragraph that starts with a marker opens nothing.
  void multiParagraphCalloutsKeepOneRule() {
    const QString source = "> [!NOTE]\n>\n> First paragraph.\n>\n> Second paragraph.\n>\n"
                           "> - item one\n> - item two\n\nAfter.\n";
    DocumentView v; load(v, source);
    // List items may start an overlapping rule piece; every piece is the
    // callout's and together they run unbroken from the marker to the list.
    QVERIFY(!v.quoteBars_.isEmpty());
    for (const auto& bar : v.quoteBars_) QCOMPARE(bar.callout, 1);
    const auto* layout = v.document()->documentLayout();
    const QRectF top = layout->blockBoundingRect(v.document()->find("[!NOTE]").block());
    const QRectF bottom = layout->blockBoundingRect(v.document()->find("item two").block());
    QVERIFY(v.quoteBars_.first().rect.top() <= top.top() + 0.5);
    for (int i = 1; i < v.quoteBars_.size(); ++i)
      QVERIFY(v.quoteBars_.at(i).rect.top() <= v.quoteBars_.at(i - 1).rect.bottom() + 0.5);
    QVERIFY(v.quoteBars_.last().rect.bottom() >= bottom.bottom() - 0.5);
    QVERIFY(calloutLabelled(v, "[!NOTE]", 7, 1));
    QCOMPARE(save(v, source), source);

    const QString second = "> [!NOTE]\n>\n> [!TIP] Not a marker.\n\n> Plain.\n>\n> [!TIP] Not one either.\n";
    DocumentView w; load(w, second);
    QCOMPARE(calloutKinds(w), (QList<int>{1, 0}));
    QVERIFY(!calloutLabelled(w, "[!TIP] Not a marker.", 6, 2));
    QVERIFY(!calloutLabelled(w, "[!TIP] Not one either.", 6, 2));
    QCOMPARE(save(w, second), second);

    const QString nested = "> [!WARNING]\n> Top.\n>\n> > Nested.\n>\n> Back.\n";
    DocumentView n; load(n, nested);
    QList<int> outer; qreal left = 1e9;
    for (const auto& bar : n.quoteBars_) left = qMin(left, bar.rect.left());
    for (const auto& bar : n.quoteBars_) if (qAbs(bar.rect.left() - left) < 0.1) outer.append(bar.callout);
    QCOMPARE(outer, (QList<int>{4}));
    QCOMPARE(save(n, nested), nested);
  }
  // Rewriting or deleting the marker recolours the rule at once.
  void editingCalloutMarkerRecoloursRule() {
    const QString source = "> [!NOTE] Title\n> Body.\n\nAfter.\n";
    DocumentView v; load(v, source);
    QCOMPARE(calloutKinds(v), (QList<int>{1}));
    auto found = v.document()->find("NOTE"); QVERIFY(!found.isNull());
    v.restoreSelectionState({found.selectionStart(), found.selectionEnd()});
    commit(v, "TIP"); QCoreApplication::processEvents();
    QCOMPARE(calloutKinds(v), (QList<int>{2}));
    QVERIFY(calloutLabelled(v, "[!TIP]", 6, 2));
    QCOMPARE(save(v, source), QString(source).replace("NOTE", "TIP"));
    found = v.document()->find("[!TIP] "); QVERIFY(!found.isNull());
    v.restoreSelectionState({found.selectionStart(), found.selectionEnd()});
    QTest::keyClick(&v, Qt::Key_Backspace); QCoreApplication::processEvents();
    QCOMPARE(calloutKinds(v), (QList<int>{0}));
    found = v.document()->find("Title"); QVERIFY(!found.isNull());
    v.restoreSelectionState({found.selectionStart(), found.selectionStart()});
    commit(v, "[!CAUTION] "); QCoreApplication::processEvents();
    QCOMPARE(calloutKinds(v), (QList<int>{5}));
  }
  // A marker in code, bold or a link is ordinary content, and keeps its look.
  void formattedCalloutMarkersAreNotCallouts() {
    const QString source = "> `[!NOTE]` is syntax.\n\n> **[!TIP]** bold.\n\n> [[!WARNING]](https://example.com/) link.\n";
    DocumentView v; load(v, source);
    QVERIFY(!v.quoteBars_.isEmpty());
    for (const auto& bar : v.quoteBars_) QCOMPARE(bar.callout, 0);
    QVERIFY(!calloutLabelled(v, "[!NOTE]", 7, 1));
    QVERIFY(!calloutLabelled(v, "[!TIP]", 6, 2));
    QVERIFY(!calloutLabelled(v, "[!WARNING]", 10, 4));
    QVERIFY(v.document()->find("[!TIP]").charFormat().fontWeight() > QFont::Normal);
    QCOMPARE(save(v, source), source);
  }
  // An escaped look-alike with no space after it stays escaped once edited.
  void escapedCalloutLookAlikeStaysEscaped() {
    const QString source = "> \\[!NOTE\\]foo\n";
    DocumentView v; load(v, source);
    QCOMPARE(calloutKinds(v), (QList<int>{0}));
    QVERIFY(appendAfter(v, "foo"));
    QCOMPARE(save(v, source), QString("> \\[!NOTE\\]foo!\n"));
  }
  // Clicking the second (body) line of a single-paragraph callout must not
  // reveal [!NOTE], and loading another document clears any revealed state.
  void calloutBodyLineDoesNotRevealAndLoadResets() {
    const QString source = "> [!NOTE]\n> Body line.\n\nAfter.\n";
    DocumentView v; load(v, source);
    const QTextBlock note = v.document()->find("[!NOTE]").block();
    const int bodyPos = v.document()->find("Body").selectionStart();
    QVERIFY(bodyPos > note.position());
    v.cursor_ = QTextCursor(v.document());
    v.cursor_.setPosition(bodyPos);
    v.ensureCaretVisible();
    QCoreApplication::processEvents();
    QCOMPARE(shownFirstLine(note), QString("Note"));
    QVERIFY(!v.quoteBars_.first().revealed);
    // Moving to the first line reveals the raw marker.
    v.cursor_.setPosition(note.position() + 2);
    v.ensureCaretVisible();
    QCoreApplication::processEvents();
    QCOMPARE(shownFirstLine(note), QString("[!NOTE]"));
    QVERIFY(v.quoteBars_.first().revealed);
    // Loading another document resets revealedCallout_ cleanly.
    load(v, "Plain paragraph.\n\n> [!TIP]\n> Second doc.\n");
    QCoreApplication::processEvents();
    QVERIFY(!v.revealedCallout_.isValid());
    QCOMPARE(shownFirstLine(v.document()->find("[!TIP]").block()), QString("Tip"));
  }
  // A code block inside a callout stays tucked inside one unbroken callout box.
  void calloutWithNestedCodeBlockKeepsOneBox() {
    const QString source = "> [!TIP] Code\n> Before.\n>\n> ```rust\n> let x = 1;\n> ```\n>\n> After.\n";
    DocumentView v; load(v, source);
    QCOMPARE(calloutKinds(v), (QList<int>{2}));
    QCOMPARE(v.codeBoxes_.size(), 1);
    const QRectF calloutRect = v.calloutBox(v.quoteBars_.first());
    const QRectF codeRect = v.codeBoxes_.first().rect;
    QVERIFY2(codeRect.left() > calloutRect.left(), qPrintable(QString("%1 vs %2").arg(codeRect.left()).arg(calloutRect.left())));
    QVERIFY2(codeRect.right() < calloutRect.right(), qPrintable(QString("%1 vs %2").arg(codeRect.right()).arg(calloutRect.right())));
    QVERIFY2(codeRect.top() >= calloutRect.top() && codeRect.bottom() <= calloutRect.bottom(),
             qPrintable(QString("code [%1,%2] vs callout [%3,%4]").arg(codeRect.top()).arg(codeRect.bottom()).arg(calloutRect.top()).arg(calloutRect.bottom())));
    QCOMPARE(save(v, source), source);
  }
  // #48: a display formula wider than the column shrinks only to 75% and then
  // scrolls sideways, starting at the column's left edge; inline math still fits.
  void longDisplayMathScrollsInsteadOfShrinkingAway() {
    QString sum = "x_{1}";
    for (int i = 2; i <= 60; ++i) sum += QString(" + x_{%1}").arg(i);
    const QString source = "Intro.\n\n$$\n" + sum + "\n$$\n\nShort $" + sum + "$ inline.\n\n$$\na + b\n$$\n";
    DocumentView view; test_helpers::loadDocument(view, source, {}, QSize(640, 900), true, false); view.relayout();
    QList<QTextBlock> display;
    for (QTextBlock block = view.document()->begin(); block.isValid(); block = block.next())
      if (view.singleMathFragment(block).isValid()) display.append(block);
    QCOMPARE(display.size(), 2);
    const QTextBlock longBlock = display.first();
    const qreal natural = view.overflowingDisplayMathWidth(longBlock);
    QVERIFY2(natural > view.contentWidth(), qPrintable(QString::number(natural)));
    QCOMPARE(view.overflowingDisplayMathWidth(display.last()), 0.0);
    QList<const DocumentView::HorizontalRegion*> scrolling;
    for (const auto& region : view.horizontalRegions_) if (!region.rounded) scrolling.append(&region);
    QCOMPARE(scrolling.size(), 1);
    QVERIFY(qAbs(scrolling.first()->maximum - (natural - view.contentWidth())) < 0.5);
    const int position = view.singleMathFragment(longBlock).position();
    const QRectF before = view.mathObjectViewportRect(position);
    QVERIFY2(qAbs(before.left() - view.contentLeft()) < 1, qPrintable(QString("%1 vs %2").arg(before.left()).arg(view.contentLeft())));
    view.horizontalOffsets_[scrolling.first()->node] = 1e6;
    view.rebuildDecorations();
    const QRectF after = view.mathObjectViewportRect(position);
    QVERIFY(qAbs(before.left() - after.left() - (natural - view.contentWidth())) < 1);
    // The inline copy still shrinks to the line.
    const QTextBlock inlineBlock = view.document()->find(QStringLiteral("Short")).block();
    for (auto it = inlineBlock.begin(); !it.atEnd(); ++it)
      if (it.fragment().text() == QString(QChar::ObjectReplacementCharacter))
        QVERIFY(view.mathObjectSize(it.fragment().charFormat()).width() <= view.contentWidth() + 0.5);
    QCOMPARE(save(view, source), source);
  }
  void nestedLongDisplayMathFitsItsRoom() {
    // A quote or list cannot scroll a formula sideways, so it must not stop
    // shrinking at 75% and get its right side clipped.
    // (At 75% this formula is wider than the whole column; see above.)
    QString sum = "x_{1}";
    for (int i = 2; i <= 60; ++i) sum += QString(" + x_{%1}").arg(i);
    const QString source = "Intro.\n\n> $$\n> " + sum + "\n> $$\n\n- item\n\n  $$\n  " + sum + "\n  $$\n";
    DocumentView view; test_helpers::loadDocument(view, source, {}, QSize(640, 900), true, false); view.relayout();
    QList<QTextBlock> display;
    for (QTextBlock block = view.document()->begin(); block.isValid(); block = block.next()) {
      const QTextFragment math = view.singleMathFragment(block);
      if (math.isValid() && math.charFormat().boolProperty(QTextFormat::UserProperty + 46)) display.append(block);
    }
    QCOMPARE(display.size(), 2);
    for (const QTextBlock& block : display) {
      const QTextFragment math = view.singleMathFragment(block);
      const int position = math.position();
      QVERIFY(!math.charFormat().boolProperty(QTextFormat::UserProperty + 57));
      QVERIFY(!view.scrollableDisplayMathBlock(block));
      QCOMPARE(view.overflowingDisplayMathWidth(block), 0.0);
      const qreal room = view.mathAvailableWidth(position);
      QVERIFY2(room < view.contentWidth(), qPrintable(QString::number(room)));
      const qreal width = view.mathObjectSize(math.charFormat(), position).width();
      QVERIFY2(width <= room + 0.5, qPrintable(QString("%1 > %2").arg(width).arg(room)));
      const QRectF rect = view.mathObjectViewportRect(position);
      QVERIFY2(rect.right() <= view.contentLeft() + view.contentWidth() + 0.5,
               qPrintable(QString("%1 vs %2").arg(rect.right()).arg(view.contentLeft() + view.contentWidth())));
    }
    for (const auto& region : view.horizontalRegions_) QVERIFY(region.rounded);
    QCOMPARE(save(view, source), source);
  }
  void editingWideDisplayMathKeepsHorizontalScroll() {
    QString sum = "x_{1}";
    for (int i = 2; i <= 60; ++i) sum += QString(" + x_{%1}").arg(i);
    const QString source = "Intro.\n\n$$\n" + sum + "\n$$\n\nAfter.\n";
    DocumentView view; test_helpers::loadDocument(view, source, {}, QSize(640, 900), true, false); view.relayout();
    QTextBlock longBlock;
    for (QTextBlock block = view.document()->begin(); block.isValid(); block = block.next())
      if (view.singleMathFragment(block).isValid()) longBlock = block;
    QVERIFY(longBlock.isValid());
    const int position = view.singleMathFragment(longBlock).position();
    const auto region = [&]() -> const DocumentView::HorizontalRegion* {
      for (const auto& r : view.horizontalRegions_) if (!r.rounded) return &r;
      return nullptr;
    };
    QVERIFY(region());
    const qreal maximum = region()->maximum;
    QVERIFY(maximum > 48);
    const qreal scrolled = qRound(maximum / 3);
    view.horizontalOffsets_[region()->node] = scrolled;
    view.rebuildDecorations();
    QCOMPARE(region()->scroll, scrolled);
    // Committing an unchanged formula and then an edited one: the caret lands
    // after the one-character formula, which must not drag the view right.
    for (const QString& tex : {sum, sum + " + y"}) {
      QVERIFY(view.editMathAt(position));
      view.setMathEditorText(tex);
      view.commitMathEditor(true);
      QCOMPARE(view.cursor_.position(), position + 1);
      view.relayout();
      QVERIFY(region());
      QVERIFY2(qAbs(region()->scroll - scrolled) < 0.5, qPrintable(QString("%1 vs %2 (max %3)").arg(region()->scroll).arg(scrolled).arg(region()->maximum)));
      QVERIFY(region()->scroll < region()->maximum);
    }
    // The edited formula is still the scrollable top-level one.
    const QTextFragment math = view.singleMathFragment(view.document()->findBlock(position));
    QVERIFY(math.charFormat().boolProperty(QTextFormat::UserProperty + 57));
    QCOMPARE(math.charFormat().stringProperty(QTextFormat::UserProperty + 45), sum + " + y");
    QVERIFY(view.overflowingDisplayMathWidth(view.document()->findBlock(position)) > view.contentWidth());
  }
  // Task list checkboxes never spill into negative x coordinates.
  void taskListMarkerStaysInsideColumn() {
    const QString source = "- [x] Done item\n- [ ] Open item\n";
    DocumentView v; load(v, source);
    for (QTextBlock b = v.document()->begin(); b.isValid(); b = b.next()) {
      if (!b.blockFormat().hasProperty(QTextFormat::UserProperty + 36)) continue;
      QVERIFY2(b.blockFormat().leftMargin() + b.blockFormat().textIndent() >= 0.0,
               qPrintable(QString("margin=%1 indent=%2").arg(b.blockFormat().leftMargin()).arg(b.blockFormat().textIndent())));
    }
    QCOMPARE(save(v, source), source);
  }

  void contextMenuCopyLatexCopiesRawTexWithoutDelimiters() {
    QClipboard* clipboard = QGuiApplication::clipboard();
    QVERIFY(clipboard != nullptr);
    const QString previousClipboard = clipboard->text();
    const auto restoreClipboard = qScopeGuard([clipboard, previousClipboard] {
      clipboard->setText(previousClipboard);
    });

    const QString source = QStringLiteral("plain $x^2 + 1$\n\n$$\n\\frac{a}{b}\n$$\n");
    DocumentView view;
    view.resize(700, 500);
    view.show();
    load(view, source);
    QVERIFY(QTest::qWaitForWindowExposed(&view));

    int inlinePos = -1;
    int displayPos = -1;
    for (QTextBlock block = view.document()->begin(); block.isValid(); block = block.next()) {
      for (auto it = block.begin(); !it.atEnd(); ++it) {
        const QTextFragment fragment = it.fragment();
        if (!fragment.isValid() || fragment.text() != QString(QChar::ObjectReplacementCharacter)) continue;
        const QTextCharFormat format = fragment.charFormat();
        if (!format.hasProperty(QTextFormat::UserProperty + 45)) continue;
        if (format.boolProperty(QTextFormat::UserProperty + 46)) displayPos = fragment.position();
        else inlinePos = fragment.position();
      }
    }
    QVERIFY(inlinePos >= 0);
    QVERIFY(displayPos >= 0);

    const QRectF inlineRect = view.mathObjectViewportRect(inlinePos);
    const QRectF displayRect = view.mathObjectViewportRect(displayPos);
    QVERIFY(!inlineRect.isEmpty());
    QVERIFY(!displayRect.isEmpty());

    const QString copyLabel = ui::tr("复制 LaTeX");
    auto openContextMenu = [&](const QPoint& pos, QContextMenuEvent::Reason reason, bool triggerCopy, bool* triggered) {
      QStringList actions;
      if (triggered) *triggered = false;
      QTimer::singleShot(0, &view, [&] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) menu = view.findChild<QMenu*>(QStringLiteral("documentMenu"));
        if (!menu) return;
        for (QAction* action : menu->actions()) {
          if (!action->isSeparator()) actions << action->text();
          if (triggerCopy && action->text() == copyLabel) {
            action->trigger();
            if (triggered) *triggered = true;
          }
        }
        menu->close();
      });
      QContextMenuEvent menuEvent(reason, pos, view.viewport()->mapToGlobal(pos));
      view.contextMenuEvent(&menuEvent);
      return actions;
    };

    bool triggered = false;
    clipboard->setText(QStringLiteral("sentinel"));
    const QStringList inlineActions =
        openContextMenu(inlineRect.center().toPoint(), QContextMenuEvent::Mouse, true, &triggered);
    QVERIFY(inlineActions.contains(copyLabel));
    QVERIFY(triggered);
    QCOMPARE(clipboard->text(), QStringLiteral("x^2 + 1"));
    QVERIFY(!clipboard->text().contains(QLatin1Char('$')));

    clipboard->setText(QStringLiteral("sentinel"));
    const QStringList displayActions =
        openContextMenu(displayRect.center().toPoint(), QContextMenuEvent::Mouse, true, &triggered);
    QVERIFY(displayActions.contains(copyLabel));
    QVERIFY(triggered);
    QCOMPARE(clipboard->text(), QStringLiteral("\\frac{a}{b}"));
    QVERIFY(!clipboard->text().contains(QLatin1Char('$')));

    const QPoint plainPoint(view.contentLeft() + 4, qRound(inlineRect.center().y()));
    QVERIFY(!inlineRect.adjusted(-2, -2, 2, 2).contains(plainPoint));
    const QStringList plainActions =
        openContextMenu(plainPoint, QContextMenuEvent::Mouse, false, nullptr);
    QVERIFY(!plainActions.contains(copyLabel));

    const QStringList keyboardActions =
        openContextMenu(inlineRect.center().toPoint(), QContextMenuEvent::Keyboard, false, nullptr);
    QVERIFY(!keyboardActions.contains(copyLabel));

    QVERIFY(view.pendingEdits().isEmpty());
    QVERIFY(!view.document()->isUndoAvailable());
    QCOMPARE(save(view, source), source);
  }

  void selectedTaskCheckboxHidesUnderlyingGlyph() {
    const QString source = QStringLiteral("- [x] Task One\n- [x] Task Two\n");
    DocumentView view;
    view.resize(640, 400);
    view.show();
    load(view, source);
    QVERIFY(QTest::qWaitForWindowExposed(&view));

    QTextBlock block;
    for (QTextBlock b = view.document()->begin(); b.isValid(); b = b.next()) {
      if (b.blockFormat().hasProperty(QTextFormat::UserProperty + 36)) {
        block = b;
        break;
      }
    }
    QVERIFY(block.isValid());
    const auto fragment = block.begin().fragment();
    QVERIFY(fragment.isValid());

    view.restoreSelectionState({block.position(), view.document()->characterCount() - 1});
    QVERIFY(view.selectionState().second > view.selectionState().first);
    // Set an unmistakable selection palette after load/show so offscreen
    // platform defaults (where HighlightedText may equal white) cannot alias it.
    QPalette pal = view.palette();
    pal.setColor(QPalette::Highlight, QColor(0x20, 0x40, 0x80));
    pal.setColor(QPalette::HighlightedText, QColor(0xFF, 0x00, 0x80));
    view.setPalette(pal);
    const QImage shot = view.viewport()->grab().toImage().convertToFormat(QImage::Format_RGB32);
    QVERIFY(!shot.isNull());

    const auto* layout = block.layout();
    QVERIFY(layout && layout->lineCount() > 0);
    const QTextLine line = layout->lineAt(0);
    const QRectF bounds = view.document()->documentLayout()->blockBoundingRect(block);
    const int markerEnd = fragment.position() + fragment.length() - block.position();
    const qreal markerX0 = bounds.left() + line.cursorToX(0);
    const qreal markerX1 = bounds.left() + line.cursorToX(markerEnd);
    const qreal textX1 = bounds.left() + line.cursorToX(block.text().size());

    const qreal dpr = shot.devicePixelRatio();
    const int vyTop = qMax(0, qRound((view.topPadding() + bounds.top() + line.y()) * dpr));
    const int vyBottom = qMin(shot.height() - 1, qRound((view.topPadding() + bounds.top() + line.y() + line.height()) * dpr));
    const int mx0 = qMax(0, qRound((view.contentLeft() + markerX0) * dpr));
    const int mx1 = qMin(shot.width() - 1, qRound((view.contentLeft() + markerX1) * dpr));
    const int tx1 = qMin(shot.width() - 1, qRound((view.contentLeft() + textX1) * dpr));
    auto isMagentaText = [](const QColor& px) {
      return px.red() > 160 && px.green() < 90 && px.blue() > 80;
    };

    int leakedMarkerPixels = 0;
    for (int y = vyTop; y <= vyBottom; ++y) {
      for (int x = mx0; x < mx1; ++x) {
        if (isMagentaText(shot.pixelColor(x, y))) ++leakedMarkerPixels;
      }
    }
    int selectedBodyPixels = 0;
    for (int y = vyTop; y <= vyBottom; ++y) {
      for (int x = mx1; x <= tx1; ++x) {
        if (isMagentaText(shot.pixelColor(x, y))) ++selectedBodyPixels;
      }
    }
    QCOMPARE(leakedMarkerPixels, 0);
    QVERIFY2(selectedBodyPixels > 0, "Selected task text should paint with HighlightedText");
  }

  void exportTaskCheckboxKeepsOriginalVerticalPosition() {
    const QString source = QStringLiteral("- [x] Task One\n- [ ] Task Two\n");
    DocumentView view;
    view.resize(640, 400);
    view.show();
    load(view, source);
    QVERIFY(QTest::qWaitForWindowExposed(&view));

    QTextBlock firstTask;
    for (QTextBlock b = view.document()->begin(); b.isValid(); b = b.next()) {
      if (b.blockFormat().hasProperty(QTextFormat::UserProperty + 36)) {
        firstTask = b;
        break;
      }
    }
    QVERIFY(firstTask.isValid());

    // Also create a screen selection covering the task markers to verify export ignores it.
    view.restoreSelectionState({firstTask.position(), view.document()->characterCount() - 1});
    QPalette pal = view.palette();
    pal.setColor(QPalette::Highlight, QColor(0x20, 0x40, 0x80));
    pal.setColor(QPalette::HighlightedText, QColor(0xFF, 0x00, 0x80));
    view.setPalette(pal);

    QAbstractTextDocumentLayout::PaintContext screenCtx;
    screenCtx.clip = QRectF(0, 0, view.contentWidth(), 400);
    QAbstractTextDocumentLayout::Selection sel;
    sel.cursor = QTextCursor(view.document());
    sel.cursor.setPosition(firstTask.position());
    sel.cursor.setPosition(view.document()->characterCount() - 1, QTextCursor::KeepAnchor);
    sel.format.setBackground(QColor(0x20, 0x40, 0x80));
    sel.format.setForeground(QColor(0xFF, 0x00, 0x80));
    screenCtx.selections.append(sel);

    QAbstractTextDocumentLayout::PaintContext exportCtx;
    exportCtx.clip = screenCtx.clip;

    const auto screenMarkers = view.hideListMarkers(screenCtx, false);
    const auto exportMarkers = view.hideListMarkers(exportCtx, true);
    QCOMPARE(screenMarkers.checkboxes.size(), 2);
    QCOMPARE(exportMarkers.checkboxes.size(), 2);
    QCOMPARE(exportCtx.selections.size(), 2);
    QVERIFY(screenCtx.selections.size() > 2);

    const QFontMetricsF metrics(theme::bodyFont(16));
    int index = 0;
    for (QTextBlock b = view.document()->begin(); b.isValid(); b = b.next()) {
      if (!b.blockFormat().hasProperty(QTextFormat::UserProperty + 36)) continue;
      const QRectF bounds = view.document()->documentLayout()->blockBoundingRect(b);
      const QTextLine line = b.layout()->lineAt(0);
      const qreal expectedExportCenterY = bounds.top() + line.y() + line.ascent() - metrics.xHeight() / 2;
      const qreal expectedScreenCenterY = bounds.top() + line.y() + (line.ascent() + line.descent()) / 2.0;
      QVERIFY2(qAbs(exportMarkers.checkboxes[index].rect.center().y() - expectedExportCenterY) < 0.01,
               qPrintable(QStringLiteral("exportCenterY=%1 expected=%2")
                              .arg(exportMarkers.checkboxes[index].rect.center().y())
                              .arg(expectedExportCenterY)));
      QVERIFY2(qAbs(screenMarkers.checkboxes[index].rect.center().y() - expectedScreenCenterY) < 0.01,
               qPrintable(QStringLiteral("screenCenterY=%1 expected=%2")
                              .arg(screenMarkers.checkboxes[index].rect.center().y())
                              .arg(expectedScreenCenterY)));
      QCOMPARE(exportMarkers.checkboxes[index].colour, theme::text());
      QCOMPARE(screenMarkers.checkboxes[index].colour, QColor(0xFF, 0x00, 0x80));
      ++index;
    }
    QCOMPARE(index, 2);

    // Smoke-check paintExport draws cleanly with forExport = true.
    QImage exported(qCeil(view.contentWidth()), 200, QImage::Format_ARGB32);
    exported.fill(Qt::white);
    QPainter painter(&exported);
    view.paintExport(&painter, QRectF(0, 0, view.contentWidth(), 200));
    painter.end();
    QVERIFY(!exported.isNull());
  }
};
QTEST_MAIN(FidelityRegressions)
#include "fidelity_regressions.moc"
