#include <QtWidgets>
#include <QtTest>
#include <algorithm>
#include "bridge.h"
#include "document_view.h"
#include "theme.h"
#include "test_helpers.h"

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
};
QTEST_MAIN(FidelityRegressions)
#include "fidelity_regressions.moc"