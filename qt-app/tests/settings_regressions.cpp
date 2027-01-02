#include <QtMath>
#include <QtTest>
#include <QtWidgets>
#include <QNetworkAccessManager>

#include "app_settings.h"
#include "app_style.h"
#include "bridge.h"
#include "chrome.h"
#include "document_view.h"
#include "file_tree_panel.h"
#include "main_window.h"
#include "settings_page.h"
#include "source_view.h"
#include "tab_strip.h"
#include "theme.h"
#include "ui_language.h"
#include "test_helpers.h"
#include "ui_text.h"
#include "app_update.h"
#include "update_check.h"
#include "whats_new.h"
#include "wiki_index.h"

using app_settings::LanguageChoice;
using app_settings::Preferences;
using app_settings::ReadingWidth;
using app_settings::TextSize;
using app_settings::ThemeChoice;

// Settings (0.2.0): theme, top bar auto-hide, UI language, update check and
// About. Defaults must reproduce the earlier behaviour exactly, changes apply
// at once and persist through app_settings (Vellora.ini when portable).
// Settings is a page in place of the document area, laid out by width.
// VELLORA_SETTINGS_SHOTS=<folder> saves screenshots of the page and bar.
namespace {
// While it lives, the app reports the version the newest notes were written
// for (what's new); the suite's own version after.
struct RunningNotesVersion {
  RunningNotesVersion() { QCoreApplication::setApplicationVersion(whats_new::entries().first().version); }
  ~RunningNotesVersion() { QCoreApplication::setApplicationVersion(QStringLiteral("0.2.0")); }
};

QByteArray buildLongMarkdown(int sections, const QByteArray& marker = QByteArray()) {
  QByteArray text;
  for (int s = 1; s <= sections; ++s) {
    text += "# Section " + QByteArray::number(s) + "\n\n";
    for (int p = 0; p < 5; ++p) {
      text += "Section " + QByteArray::number(s) + " paragraph " + QByteArray::number(p) +
              " holds enough words to wrap across multiple lines at narrow and wide windows alike.";
      if (!marker.isEmpty()) text += " " + marker;
      text += "\n\n";
    }
  }
  return text;
}
}  // namespace

class SettingsRegressions : public QObject {
  Q_OBJECT
  QTemporaryDir files_;
  QTemporaryDir settingsDir_;
  QString guide_;
  QSettings::Format format_ = QSettings::NativeFormat;

  static void write(const QString& path, const QByteArray& bytes) {
    if (!test_helpers::writeBytes(path, bytes)) qFatal("fixture write");
  }
  static void waitIdle(MainWindow& w) { test_helpers::waitIdle(w, 50); }

  static void openRestored(MainWindow& w, const QString& path, bool source = false,
                           QSize size = QSize(900, 700)) {
    w.restoreWorkspace();
    w.resize(size);
    w.show();
    w.openPath(path, source);
    waitIdle(w);
  }
  static QToolButton* named(QWidget* parent, const QString& name) { return test_helpers::findByAccessibleName(parent, name); }
  static void clearStore() {
    QSettings settings;
    settings.clear();
    settings.sync();
  }
  // Offscreen windows open under the pointer's (0, 0): move it onto the
  // document, as a reader's pointer would be, so the bar is not "under mouse".
  static void pointAtDocument(MainWindow& w) {
    auto* view = w.findChild<DocumentView*>();
    const QPoint centre = view->viewport()->rect().center();
    auto* toolbar = w.findChild<Toolbar*>();
    QTest::mouseMove(toolbar, toolbar->rect().center());
    QTest::mouseMove(view->viewport(), centre - QPoint(7, 7));
    QTest::mouseMove(view->viewport(), centre);
    QTRY_VERIFY(!w.findChild<Toolbar*>()->underMouse());
  }
  static void ctrlComma(QWidget* target) {
    QTest::keyClick(target, Qt::Key_Comma, Qt::ControlModifier);
  }
  void shot(QWidget* widget, const QString& name) {
    test_helpers::saveEnvScreenshot("VELLORA_SETTINGS_SHOTS", widget, name + QStringLiteral(".png"));
  }

  // Every visible label or button in `root` whose text does not fit its box.
  static QStringList clipped(QWidget* root) {
    QStringList problems;
    for (auto* label : root->findChildren<QLabel*>()) {
      if (!label->isVisibleTo(root) || label->text().isEmpty()) continue;
      const QFontMetrics metrics(label->font());
      const QRect box = label->contentsRect();
      if (label->wordWrap()) {
        const int needed = label->heightForWidth(label->width());
        if (needed > label->height() + 1)
          problems << QStringLiteral("wrapped label %1 needs %2px, has %3px")
                          .arg(label->text()).arg(needed).arg(label->height());
      } else if (metrics.horizontalAdvance(label->text()) > box.width() + 1) {
        problems << QStringLiteral("label %1 needs %2px, has %3px")
                        .arg(label->text()).arg(metrics.horizontalAdvance(label->text())).arg(box.width());
      }
    }
    for (auto* button : root->findChildren<QPushButton*>()) {
      if (!button->isVisibleTo(root) || button->text().isEmpty()) continue;
      if (qobject_cast<SegmentedControl*>(button->parentWidget())) continue;
      const int needed = button->fontMetrics().horizontalAdvance(button->text()) + 12;
      if (needed > button->width())
        problems << QStringLiteral("button %1 needs %2px, has %3px")
                        .arg(button->text()).arg(needed).arg(button->width());
    }
    for (auto* list : root->findChildren<QListWidget*>()) {
      if (!list->isVisibleTo(root)) continue;
      const QFontMetrics metrics(theme::uiFont(14, QFont::DemiBold));
      for (int i = 0; i < list->count(); ++i) {
        const QRect rect = list->visualItemRect(list->item(i));
        // 12 px inset each side, plus room for the chevron when narrow.
        const int room = rect.width() - 24 - (rect.width() > 300 ? 24 : 0);
        if (metrics.horizontalAdvance(list->item(i)->text()) > room)
          problems << QStringLiteral("category %1 needs %2px, has %3px")
                          .arg(list->item(i)->text()).arg(metrics.horizontalAdvance(list->item(i)->text())).arg(room);
        if (rect.bottom() >= list->viewport()->height())
          problems << QStringLiteral("category %1 is cut off").arg(list->item(i)->text());
      }
    }
    for (auto* select : root->findChildren<SelectBox*>()) {
      if (!select->isVisibleTo(root)) continue;
      const QFontMetrics metrics(theme::uiFont(13));
      // 12 px before the text, 32 px for the chevron.
      for (int i = 0; i < select->count(); ++i) {
        if (metrics.horizontalAdvance(select->label(i)) + 44 > select->width())
          problems << QStringLiteral("option %1 needs %2px, has %3px")
                          .arg(select->label(i)).arg(metrics.horizontalAdvance(select->label(i)) + 44).arg(select->width());
      }
    }
    // Nothing sticks out past the right edge of the box it sits in.
    for (auto* widget : root->findChildren<QWidget*>()) {
      if (!widget->isVisibleTo(root) || !widget->parentWidget() || widget->isWindow()) continue;
      if (qobject_cast<QScrollBar*>(widget)) continue;
      QWidget* parent = widget->parentWidget();
      if (qobject_cast<SegmentedControl*>(parent) || parent->objectName() == QStringLiteral("qt_scrollarea_viewport"))
        continue;
      if (widget->geometry().right() > parent->rect().right() + 1)
        problems << QStringLiteral("%1 %2 overflows its parent by %3px")
                        .arg(QString::fromLatin1(widget->metaObject()->className()),
                             widget->objectName().isEmpty() ? widget->accessibleName() : widget->objectName())
                        .arg(widget->geometry().right() - parent->rect().right());
    }
    return problems;
  }

 private slots:
  void initTestCase() {
    QVERIFY(files_.isValid());
    QVERIFY(settingsDir_.isValid());
    // Never the user's settings: an INI store private to this run.
    format_ = QSettings::defaultFormat();
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir_.path());
    QCoreApplication::setOrganizationName(QStringLiteral("Vellora Settings Tests"));
    QCoreApplication::setApplicationName(QStringLiteral("Vellora"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.2.0"));
    // As main.cpp sets up the application, so screenshots match the app.
    test_helpers::installAppUiStyle(true);
    guide_ = files_.filePath(QStringLiteral("guide.md"));
    QByteArray text = "# Guide\n\n";
    for (int i = 0; i < 80; ++i) text += "Paragraph " + QByteArray::number(i) + " of the reading test.\n\n";
    write(guide_, text);
  }
  void cleanupTestCase() { QSettings::setDefaultFormat(format_); }
  void init() {
    clearStore();
    theme::setMode(theme::Mode::System);
    theme::setTextScale(1.0);
    theme::setDocumentMaxWidth(800);
    app_settings::configure(QString());
    ui_language::apply(*qApp, ui_language::startupChoice(QString()));
  }

  // -------------------------------------------------------------- versions

  void versionsCompareNumerically() {
    using update_check::compareVersions;
    using update_check::parseVersion;
    QCOMPARE(parseVersion(QStringLiteral("v0.2.0")), (QVector<int>{0, 2, 0}));
    QCOMPARE(parseVersion(QStringLiteral("0.10.1")), (QVector<int>{0, 10, 1}));
    QCOMPARE(parseVersion(QStringLiteral("V1.2-beta.1")), (QVector<int>{1, 2}));
    QVERIFY(parseVersion(QStringLiteral("latest")).isEmpty());
    QVERIFY(parseVersion(QStringLiteral("1..2")).isEmpty());
    QVERIFY(parseVersion(QString()).isEmpty());
    QCOMPARE(compareVersions(QStringLiteral("v0.2.1"), QStringLiteral("0.2.0")), 1);
    QCOMPARE(compareVersions(QStringLiteral("v0.2.0"), QStringLiteral("0.2.0")), 0);
    QCOMPARE(compareVersions(QStringLiteral("v0.1.8"), QStringLiteral("0.2.0")), -1);
    // Numeric, not text: 0.10 is newer than 0.9.
    QCOMPARE(compareVersions(QStringLiteral("0.10.0"), QStringLiteral("0.9.9")), 1);
    QCOMPARE(compareVersions(QStringLiteral("1.2"), QStringLiteral("1.2.0")), 0);
    QCOMPARE(compareVersions(QStringLiteral("1.0.0"), QStringLiteral("0.99.99")), 1);
    // A pre-release precedes its release; build metadata does not order.
    QCOMPARE(compareVersions(QStringLiteral("0.3.0-rc1"), QStringLiteral("0.3.0")), -1);
    QCOMPARE(compareVersions(QStringLiteral("0.3.0"), QStringLiteral("0.3.0-rc1")), 1);
    QCOMPARE(compareVersions(QStringLiteral("0.3.0+linux"), QStringLiteral("0.3.0")), 0);
    // Garbage never claims to be newer.
    QCOMPARE(compareVersions(QStringLiteral("nightly"), QStringLiteral("0.2.0")), 0);
  }

  void releaseResponseIsInterpreted() {
    using update_check::interpret;
    using Status = update_check::Result::Status;
    const auto newer = interpret(
        R"({"tag_name":"v0.3.0","html_url":"https://github.com/mirad-tech/vellora/releases/tag/v0.3.0"})",
        QStringLiteral("0.2.0"));
    QCOMPARE(newer.status, Status::NewVersion);
    QCOMPARE(newer.version, QStringLiteral("0.3.0"));
    QCOMPARE(newer.page, QUrl(QStringLiteral("https://github.com/mirad-tech/vellora/releases/tag/v0.3.0")));
    const auto same = interpret(R"({"tag_name":"v0.2.0","html_url":""})", QStringLiteral("0.2.0"));
    QCOMPARE(same.status, Status::UpToDate);
    const auto older = interpret(R"({"tag_name":"v0.1.8"})", QStringLiteral("0.2.0"));
    QCOMPARE(older.status, Status::UpToDate);
    // Only the project's own release pages are ever opened.
    const auto foreign = interpret(R"({"tag_name":"v9.0.0","html_url":"https://example.com/x"})",
                                   QStringLiteral("0.2.0"));
    QCOMPARE(foreign.status, Status::NewVersion);
    QCOMPARE(foreign.page, update_check::releasesPage());
    QCOMPARE(interpret("not json", QStringLiteral("0.2.0")).status, Status::Error);
    QCOMPARE(interpret(R"({"message":"Not Found"})", QStringLiteral("0.2.0")).status, Status::Error);
    QVERIFY(!interpret("{}", QStringLiteral("0.2.0")).error.isEmpty());
  }

  // -------------------------------------------------------------- defaults

  void defaultsReproduceEarlierBehaviour() {
    const Preferences defaults;
    QCOMPARE(defaults.theme, ThemeChoice::System);
    QVERIFY(!defaults.autoHideToolbar);
    QCOMPARE(defaults.language, LanguageChoice::System);
    QVERIFY(!defaults.checkUpdatesAtStartup);
    QCOMPARE(defaults.textSize, TextSize::Standard);
    QCOMPARE(defaults.readingWidth, ReadingWidth::Standard);
    QVERIFY(!defaults.restoreLastFile);
    QCOMPARE(app_settings::textScale(defaults.textSize), 1.0);
    QCOMPARE(app_settings::readingWidthPixels(defaults.readingWidth), 800);
    {
      QSettings settings;
      QCOMPARE(app_settings::loadPreferences(settings), defaults);
    }
    MainWindow w;
    w.restoreWorkspace();
    w.resize(900, 700);
    w.show();
    w.openPath(guide_);
    waitIdle(w);
    QCOMPARE(w.preferences(), defaults);
    QCOMPARE(theme::mode(), theme::Mode::System);
    QCOMPARE(theme::textScale(), 1.0);
    QCOMPARE(theme::documentMaxWidth(), 800);
    QCOMPARE(w.findChild<DocumentView*>()->document()->defaultFont().pixelSize(), 16);
    // Without the setting the bar never fades and carries no effect at all.
    auto* toolbar = w.findChild<Toolbar*>();
    w.autoHideToolbarNow();
    QVERIFY(!w.toolbarHidden());
    QVERIFY(toolbar->graphicsEffect() == nullptr);
    QVERIFY(toolbar->isVisible());
    // No network unless the user asks or turns on the startup check.
    QTest::qWait(3300);
    QVERIFY(w.findChild<QNetworkAccessManager*>() == nullptr);
    // Restoring and saving the workspace stores no preference keys.
    w.close();
    QSettings settings;
    for (const QString& key : settings.allKeys()) {
      QVERIFY2(!key.startsWith(QStringLiteral("appearance/")) && !key.startsWith(QStringLiteral("ui/")) &&
                   !key.startsWith(QStringLiteral("updates/")) && !key.startsWith(QStringLiteral("session/")) &&
                   key != QStringLiteral("toolbar/autoHide"),
               qPrintable(key));
    }
  }

  void openTargetIsThisTabByDefaultAndPersists() {
    QCOMPARE(Preferences().openTarget, app_settings::OpenTarget::CurrentTab);
    QSettings settings;
    QCOMPARE(app_settings::loadPreferences(settings).openTarget, app_settings::OpenTarget::CurrentTab);
    Preferences chosen;
    chosen.openTarget = app_settings::OpenTarget::NewTab;
    app_settings::savePreferences(settings, chosen);
    QCOMPARE(settings.value(QStringLiteral("editing/openTarget")).toString(), QStringLiteral("newTab"));
    QCOMPARE(app_settings::loadPreferences(settings).openTarget, app_settings::OpenTarget::NewTab);
    QCOMPARE(app_settings::loadPreferences(settings), chosen);
    // Back to the default: the key goes.
    app_settings::savePreferences(settings, Preferences());
    QVERIFY(!settings.contains(QStringLiteral("editing/openTarget")));
    QCOMPARE(app_settings::loadPreferences(settings).openTarget, app_settings::OpenTarget::CurrentTab);
  }

  void unknownStoredValuesReadAsDefaults() {
    QSettings settings;
    settings.setValue(QStringLiteral("appearance/theme"), QStringLiteral("purple"));
    settings.setValue(QStringLiteral("ui/language"), QStringLiteral("fr"));
    QCOMPARE(app_settings::loadPreferences(settings), Preferences());
  }

  void storedChoicesRoundTrip_data() {
    QTest::addColumn<QString>("key");
    QTest::addColumn<QString>("stored");
    const auto choices = [](const char* key, const char* values) {
      for (const QString& value : QString::fromLatin1(values).split(' '))
        QTest::addRow("%s-%s", key, qPrintable(value)) << QString::fromLatin1(key) << value;
    };
    choices("appearance/theme", "light dark");
    choices("ui/language", "zh en");
    choices("appearance/textSize", "small large larger");
    choices("appearance/readingWidth", "narrow wide");
    choices("editing/autoSave", "off leave");
    choices("editing/externalChange", "reload");
    choices("editing/defaultView", "source last");
    choices("editing/openTarget", "newTab");
    choices("export/paper", "letter");
    choices("export/margin", "narrow wide");
    choices("appearance/lineSpacing", "compact relaxed");
  }

  void storedChoicesRoundTrip() {
    QFETCH(QString, key);
    QFETCH(QString, stored);
    QSettings settings;
    settings.setValue(key, stored);
    const auto chosen = app_settings::loadPreferences(settings);
    QVERIFY(chosen != Preferences());
    settings.remove(key);
    app_settings::savePreferences(settings, chosen);
    QCOMPARE(settings.value(key).toString(), stored);
    settings.setValue(key, QStringLiteral("unknown"));
    QCOMPARE(app_settings::loadPreferences(settings), Preferences());
    app_settings::savePreferences(settings, Preferences());
    QVERIFY(!settings.contains(key));
  }

  // -------------------------------------------------------------- persistence

  void preferencesPersistAndRestore() {
    Preferences chosen;
    chosen.theme = ThemeChoice::Dark;
    chosen.autoHideToolbar = true;
    chosen.language = LanguageChoice::English;
    // Kept off here: on would start a real network check after restore.
    chosen.checkUpdatesAtStartup = false;
    {
      MainWindow w;
      w.restoreWorkspace();
      w.setPreferences(chosen);
      QCOMPARE(theme::mode(), theme::Mode::Dark);
      QVERIFY(theme::isDark());
    }
    {
      QSettings settings;
      QCOMPARE(settings.value(QStringLiteral("appearance/theme")).toString(), QStringLiteral("dark"));
      QCOMPARE(settings.value(QStringLiteral("toolbar/autoHide")).toBool(), true);
      QCOMPARE(settings.value(QStringLiteral("ui/language")).toString(), QStringLiteral("en"));
      QVERIFY(!settings.contains(QStringLiteral("updates/checkAtStartup")));
    }
    theme::setMode(theme::Mode::System);
    {
      MainWindow w;
      w.restoreWorkspace();
      QCOMPARE(w.preferences(), chosen);
      QCOMPARE(theme::mode(), theme::Mode::Dark);
      QVERIFY(theme::isDark());
      // Startup check toggled on is stored too.
      Preferences withCheck = chosen;
      withCheck.checkUpdatesAtStartup = true;
      w.setPreferences(withCheck);
      QSettings settings;
      QCOMPARE(settings.value(QStringLiteral("updates/checkAtStartup")).toBool(), true);
      // Restore Defaults removes every key again.
      w.setPreferences(Preferences());
    }
    QSettings settings;
    QVERIFY(!settings.contains(QStringLiteral("appearance/theme")));
    QVERIFY(!settings.contains(QStringLiteral("toolbar/autoHide")));
    QVERIFY(!settings.contains(QStringLiteral("ui/language")));
    QVERIFY(!settings.contains(QStringLiteral("updates/checkAtStartup")));
    QCOMPARE(theme::mode(), theme::Mode::System);
  }

  void testWindowsNeverWriteSettings() {
    // Without restoreWorkspace() (every other suite) choices apply but are not stored.
    MainWindow w;
    Preferences chosen;
    chosen.theme = ThemeChoice::Light;
    w.setPreferences(chosen);
    QCOMPARE(theme::mode(), theme::Mode::Light);
    QVERIFY(!theme::isDark());
    QSettings settings;
    QVERIFY(settings.allKeys().isEmpty());
  }

  void portableModeWritesVelloraIni() {
    const auto reset = qScopeGuard([] { app_settings::configure(QString()); });
    const QString program = files_.filePath(QStringLiteral("portable-app"));
    QVERIFY(QDir().mkpath(program));
    write(QDir(program).filePath(QStringLiteral("portable.txt")), QByteArray());
    app_settings::configure(program);
    QVERIFY(app_settings::isPortable());
    const QString ini = QDir(program).filePath(QStringLiteral("Vellora.ini"));
    QCOMPARE(QDir::fromNativeSeparators(app_settings::storageLocation()), QDir::cleanPath(ini));
    Preferences chosen;
    chosen.autoHideToolbar = true;
    chosen.theme = ThemeChoice::Light;
    {
      MainWindow w;
      w.restoreWorkspace();
      w.setPreferences(chosen);
    }
    QSettings portable(ini, QSettings::IniFormat);
    QCOMPARE(portable.value(QStringLiteral("toolbar/autoHide")).toBool(), true);
    QCOMPARE(portable.value(QStringLiteral("appearance/theme")).toString(), QStringLiteral("light"));
    // Nothing reached the per-user store.
    QSettings user;
    QVERIFY(!user.contains(QStringLiteral("toolbar/autoHide")));
    MainWindow again;
    again.restoreWorkspace();
    QCOMPARE(again.preferences(), chosen);
  }

  // -------------------------------------------------------------- settings page

  void gearAndShortcutOpenSettingsPage() {
    MainWindow w;
    w.resize(900, 700);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    auto* toolbar = w.findChild<Toolbar*>();
    QToolButton* gear = named(toolbar, ui::tr("设置"));
    QVERIFY(gear);
    QCOMPARE(gear->size(), QSize(32, 32));
    // Right edge of the bar, the other buttons one slot further left.
    QCOMPARE(gear->x(), toolbar->width() - 44);
    QCOMPARE(named(toolbar, ui::tr("侧边栏"))->x(), toolbar->width() - 80);
    QCOMPARE(named(toolbar, ui::tr("查找"))->x(), toolbar->width() - 116);
    // Native text: "Ctrl+," on Windows and Linux, the Command glyph on macOS.
    QVERIFY(gear->toolTip().contains(QKeySequence(QStringLiteral("Ctrl+,")).toString(QKeySequence::NativeText)));
    auto* view = w.findChild<DocumentView*>();

    gear->click();
    SettingsPage* page = w.settingsPage();
    QVERIFY(page);
    QVERIFY(page->isVisible());
    QCOMPARE(page->accessibleName(), ui::tr("设置"));
    QVERIFY(gear->property("active").toBool());
    // In place of the document area, below the top bar, which stays.
    QVERIFY(!view->isVisible());
    QVERIFY(toolbar->isVisible());
    QCOMPARE(page->geometry().top(), toolbar->geometry().bottom() + 1);
    QCOMPARE(page->width(), w.centralWidget()->width());
    QCOMPARE(page->geometry().bottom(), w.centralWidget()->height() - 1);
    QVERIFY(page->isAncestorOf(QApplication::focusWidget()));
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    QTRY_VERIFY(!w.settingsPage());
    QVERIFY(!gear->property("active").toBool());
    QVERIFY(view->isVisible());

    w.activateWindow();
    view->setFocus();
    ctrlComma(view);
    QTRY_VERIFY(w.settingsPage());
    // Ctrl+, again keeps the one page.
    SettingsPage* first = w.settingsPage();
    ctrlComma(QApplication::focusWidget());
    QCOMPARE(w.settingsPage(), first);
    // The gear closes it again.
    gear->click();
    QTRY_VERIFY(!w.settingsPage());
    QVERIFY(!gear->property("active").toBool());
    // So does the back arrow.
    w.openSettings();
    auto* back = w.settingsPage()->findChild<QToolButton*>(QStringLiteral("settingsBackButton"));
    QVERIFY(back && back->isVisible());
    QCOMPARE(back->accessibleName(), ui::tr("返回文档"));
    back->click();
    QTRY_VERIFY(!w.settingsPage());
    QVERIFY(view->isVisible());
  }

  void settingsPageKeepsDocumentStateAndUnsavedEdits() {
    MainWindow w;
    w.resize(900, 700);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.openPath(guide_);
    waitIdle(w);
    auto* view = w.findChild<DocumentView*>();
    auto* toolbar = w.findChild<Toolbar*>();
    QToolButton* save = named(toolbar, ui::tr("保存"));
    QVERIFY(save);
    QVERIFY(!save->isEnabled());

    // Reading position in the document view.
    view->verticalScrollBar()->setValue(600);
    QCoreApplication::processEvents();
    const int scroll = view->verticalScrollBar()->value();
    QVERIFY(scroll > 0);
    view->setFocus();
    ctrlComma(view);
    QTRY_VERIFY(w.settingsPage());
    QTest::qWait(50);
    // Opening settings never marks the document changed.
    QVERIFY(!save->isEnabled());
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    QTRY_VERIFY(!w.settingsPage());
    QVERIFY(view->isVisible());
    QCOMPARE(toolbar->modeSwitch()->current(), 0);
    QCOMPARE(view->verticalScrollBar()->value(), scroll);
    QVERIFY(!save->isEnabled());
    QCOMPARE(QApplication::focusWidget(), static_cast<QWidget*>(view));

    // Source mode with unsaved text, cursor and scroll.
    w.showSourceMode();
    waitIdle(w);
    auto* source = w.findChild<SourceView*>();
    QVERIFY(source->isVisible());
    QTextCursor cursor(source->document());
    cursor.movePosition(QTextCursor::End);
    source->setTextCursor(cursor);
    source->setFocus();
    QTest::keyClicks(source, QStringLiteral("unsaved tail"));
    QTRY_VERIFY(save->isEnabled());
    source->verticalScrollBar()->setValue(source->verticalScrollBar()->maximum() / 2);
    QCoreApplication::processEvents();
    const int sourceScroll = source->verticalScrollBar()->value();
    QVERIFY(sourceScroll > 0);
    const QString text = source->toPlainText();
    const int position = source->textCursor().position();
    named(toolbar, ui::tr("设置"))->click();
    QVERIFY(w.settingsPage());
    // A change made on the page applies without touching the draft.
    w.settingsPage()->findChild<QAbstractButton*>(QStringLiteral("themeTile2"))->click();
    QCOMPARE(w.preferences().theme, ThemeChoice::Dark);
    QTest::qWait(50);
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    QTRY_VERIFY(!w.settingsPage());
    QVERIFY(source->isVisible());
    QCOMPARE(toolbar->modeSwitch()->current(), 1);
    QCOMPARE(source->toPlainText(), text);
    QVERIFY(text.endsWith(QStringLiteral("unsaved tail")));
    QCOMPARE(source->textCursor().position(), position);
    QCOMPARE(source->verticalScrollBar()->value(), sourceScroll);
    QVERIFY(save->isEnabled());
    QCOMPARE(QApplication::focusWidget(), static_cast<QWidget*>(source));
    w.setPreferences(Preferences());
  }

  void documentShortcutsLeaveSettingsPage() {
    MainWindow w;
    w.resize(900, 700);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    w.openPath(guide_);
    waitIdle(w);
    w.openSettings();
    QVERIFY(w.settingsPage());
    // Find shows the document again with the search open.
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_F, Qt::ControlModifier);
    QTRY_VERIFY(!w.settingsPage());
    QVERIFY(w.findChild<SearchPanel*>()->isVisible());
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    QTRY_VERIFY(!w.findChild<SearchPanel*>()->isVisible());
    // The mode switch in the top bar does too.
    w.openSettings();
    w.findChild<Toolbar*>()->modeSwitch()->setCurrent(1);
    QTRY_VERIFY(!w.settingsPage());
    waitIdle(w);
    QVERIFY(w.findChild<SourceView*>()->isVisible());
  }

  void cardLinkHoverFollowsTheCardCorners() {
    auto cardLinkEdges = [] {
      MainWindow w;
      w.resize(1000, 700);
      w.show();
      w.openSettings();
      QStringList edges;
      SettingsPage* page = w.settingsPage();
      if (!page) return QStringList{QStringLiteral("no settings page")};
      for (auto* button : page->findChildren<QPushButton*>())
        if (button->property("cardLink").toBool()) edges << button->property("edge").toString();
      return edges;
    };
    // Homepage, issues, licence: the top and bottom rows round their hover
    // fill. The suite's own version has no notes, so About has no "更新内容".
    QCOMPARE(cardLinkEdges(), (QStringList{QStringLiteral("first"), QString(), QStringLiteral("last")}));
    // With notes for the running version, "更新内容" sits between two rows of
    // About's first card: square.
    const RunningNotesVersion version;
    QCOMPARE(cardLinkEdges(), (QStringList{QString(), QStringLiteral("first"), QString(), QStringLiteral("last")}));
  }

  void wideLayoutListsCategoriesBesideContent() {
    MainWindow w;
    w.resize(1000, 700);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    w.openSettings();
    SettingsPage* page = w.settingsPage();
    QVERIFY(page);
    QVERIFY(page->width() >= SettingsPage::kWideWidth);
    QVERIFY(page->isWide());
    QListWidget* list = page->categoryList();
    QVERIFY(list->isVisible());
    QCOMPARE(list->accessibleName(), ui::tr("设置分类"));
    QCOMPARE(list->count(), 6);
    QCOMPARE(list->item(0)->text(), ui::tr("外观"));
    QCOMPARE(list->item(1)->text(), ui::tr("编辑"));
    QCOMPARE(list->item(2)->text(), ui::tr("界面"));
    QCOMPARE(list->item(3)->text(), ui::tr("快捷键"));
    QCOMPARE(list->item(4)->text(), ui::tr("更新"));
    QCOMPARE(list->item(5)->text(), ui::tr("关于"));
    auto* themeChoice = page->findChild<QWidget*>(QStringLiteral("themeChoice"));
    auto* autoHide = page->findChild<ToggleSwitch*>(QStringLiteral("autoHideToggle"));
    auto* check = page->findChild<QPushButton*>(QStringLiteral("checkUpdatesButton"));
    auto* version = page->findChild<QLabel*>(QStringLiteral("versionLabel"));
    QVERIFY(themeChoice->isVisible());
    // The list on the left, the category on the right; no back to a list.
    QTRY_VERIFY(list->mapTo(page, QPoint()).x() + list->width() <= themeChoice->mapTo(page, QPoint()).x());
    QVERIFY(!page->findChild<QToolButton*>(QStringLiteral("settingsListBackButton"))->isVisible());
    QCOMPARE(QApplication::focusWidget(), static_cast<QWidget*>(list));

    // Up/Down move through the categories and show each at once.
    QTest::keyClick(list, Qt::Key_Down);
    QCOMPARE(page->currentCategory(), SettingsPage::Editing);
    QVERIFY(page->findChild<SelectBox*>(QStringLiteral("autoSaveChoice"))->isVisible());
    QTest::keyClick(list, Qt::Key_Down);
    QCOMPARE(page->currentCategory(), SettingsPage::Interface);
    QVERIFY(autoHide->isVisible());
    QVERIFY(!themeChoice->isVisible());
    QVERIFY(page->findChild<SelectBox*>(QStringLiteral("languageChoice"))->isVisible());
    QTest::keyClick(list, Qt::Key_Down);
    QCOMPARE(page->currentCategory(), SettingsPage::Shortcuts);
    QVERIFY(page->findChild<QLineEdit*>(QStringLiteral("shortcutFilter"))->isVisible());
    QTest::keyClick(list, Qt::Key_Down);
    QCOMPARE(page->currentCategory(), SettingsPage::Updates);
    QVERIFY(check->isVisible());
    QVERIFY(page->findChild<ToggleSwitch*>(QStringLiteral("startupCheckToggle"))->isVisible());
    QTest::keyClick(list, Qt::Key_Down);
    QCOMPARE(page->currentCategory(), SettingsPage::About);
    QVERIFY(version->isVisible());
    QVERIFY(version->text().contains(QStringLiteral("0.2.0")));
    QVERIFY(page->findChild<QLabel*>(QStringLiteral("storageLocation"))->isVisible());
    QTest::keyClick(list, Qt::Key_Up);
    QCOMPARE(page->currentCategory(), SettingsPage::Updates);
    // Enter goes into the category; the list stays beside it.
    QTest::keyClick(list, Qt::Key_Return);
    QVERIFY(check->hasFocus());
    QVERIFY(list->isVisible());
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    QTRY_VERIFY(!w.settingsPage());
    // Reopening returns to the same category.
    w.openSettings();
    QCOMPARE(w.settingsPage()->currentCategory(), SettingsPage::Updates);
    w.closeSettings();
  }

  void narrowLayoutShowsListThenCategory() {
    MainWindow w;
    w.resize(640, 700);  // the window's minimum width
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    w.openSettings();
    SettingsPage* page = w.settingsPage();
    QVERIFY(page);
    QVERIFY(!page->isWide());
    QVERIFY(page->showingCategoryList());
    QListWidget* list = page->categoryList();
    auto* themeChoice = page->findChild<QWidget*>(QStringLiteral("themeChoice"));
    auto* autoHide = page->findChild<ToggleSwitch*>(QStringLiteral("networkImagesToggle"));
    auto* check = page->findChild<QPushButton*>(QStringLiteral("checkUpdatesButton"));
    auto* listBack = page->findChild<QToolButton*>(QStringLiteral("settingsListBackButton"));
    auto* title = page->findChild<QLabel*>(QStringLiteral("categoryTitle"));
    QCOMPARE(listBack->accessibleName(), ui::tr("返回设置列表"));
    // The list alone, across the page.
    QVERIFY(list->isVisible());
    QVERIFY(list->width() > page->width() - 40);
    // Narrow from the start: the list is only as tall as its rows, with
    // Restore Defaults right below it.
    auto* reset = page->findChild<QPushButton*>(QStringLiteral("resetButton"));
    QTRY_VERIFY(reset->isVisible());
    QTRY_VERIFY(reset->mapTo(page, QPoint()).y() < list->mapTo(page, QPoint()).y() + list->height() + 40);
    QVERIFY(list->height() < 6 * 48 + 16);
    QVERIFY(!themeChoice->isVisible());
    QCOMPARE(QApplication::focusWidget(), static_cast<QWidget*>(list));

    // Down only selects; Enter opens the category with its back arrow.
    QTest::keyClick(list, Qt::Key_Down);
    QTest::keyClick(list, Qt::Key_Down);
    QCOMPARE(page->currentCategory(), SettingsPage::Interface);
    QVERIFY(page->showingCategoryList());
    QVERIFY(!autoHide->isVisible());
    QTest::keyClick(list, Qt::Key_Return);
    QVERIFY(!page->showingCategoryList());
    QVERIFY(!list->isVisible());
    QVERIFY(autoHide->isVisible());
    QVERIFY(autoHide->hasFocus());
    QVERIFY(listBack->isVisible());
    QCOMPARE(title->text(), ui::tr("界面"));
    QVERIFY(listBack->mapTo(page, QPoint()).x() < 20);
    QVERIFY(listBack->mapTo(page, QPoint()).y() < 20);
    // Esc goes back one level: to the list, then to the document.
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    QVERIFY(w.settingsPage());
    QVERIFY(page->showingCategoryList());
    QCOMPARE(QApplication::focusWidget(), static_cast<QWidget*>(list));
    QCOMPARE(page->currentCategory(), SettingsPage::Interface);

    // A click opens a category; the back arrow returns to the list.
    QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, list->visualItemRect(list->item(5)).center());
    QVERIFY(!page->showingCategoryList());
    QCOMPARE(page->currentCategory(), SettingsPage::About);
    QVERIFY(page->findChild<QLabel*>(QStringLiteral("versionLabel"))->isVisible());
    listBack->click();
    QVERIFY(page->showingCategoryList());

    // Resizing between the layouts keeps the category.
    QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, list->visualItemRect(list->item(4)).center());
    QCOMPARE(page->currentCategory(), SettingsPage::Updates);
    QVERIFY(check->isVisible());
    w.resize(1000, 700);
    QTRY_VERIFY(page->isWide());
    QCOMPARE(page->currentCategory(), SettingsPage::Updates);
    QVERIFY(list->isVisible());
    QVERIFY(check->isVisible());
    QCOMPARE(list->currentRow(), int(SettingsPage::Updates));
    w.resize(640, 700);
    QTRY_VERIFY(!page->isWide());
    QVERIFY(!page->showingCategoryList());
    QCOMPARE(page->currentCategory(), SettingsPage::Updates);
    QVERIFY(check->isVisible());
    QVERIFY(!list->isVisible());
    listBack->setFocus();
    QTest::keyClick(listBack, Qt::Key_Escape);
    QVERIFY(page->showingCategoryList());
    QCOMPARE(list->currentRow(), int(SettingsPage::Updates));
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    QTRY_VERIFY(!w.settingsPage());
    QVERIFY(w.findChild<DocumentView*>()->isVisible());
  }

  void topBarStaysVisibleWhileSettingsOpen() {
    MainWindow w;
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(900, 700), false, 50, true));
    Preferences prefs;
    prefs.autoHideToolbar = true;
    w.setPreferences(prefs);
    pointAtDocument(w);
    auto* view = w.findChild<DocumentView*>();
    view->setFocus();
    view->verticalScrollBar()->setValue(200);  // away from the top
    w.autoHideToolbarNow();
    QVERIFY(w.toolbarHidden());
    // Opening settings shows the bar, and it stays while the page is open.
    w.openSettings();
    QVERIFY(!w.toolbarHidden());
    w.autoHideToolbarNow();
    QVERIFY(!w.toolbarHidden());
    QTest::qWait(2800);
    QVERIFY(!w.toolbarHidden());
    // Turning auto-hide on from the page does not hide it either.
    w.settingsPage()->setCurrentCategory(SettingsPage::Interface);
    auto* toggle = w.settingsPage()->findChild<ToggleSwitch*>(QStringLiteral("autoHideToggle"));
    toggle->click();
    toggle->click();
    QVERIFY(w.preferences().autoHideToolbar);
    w.autoHideToolbarNow();
    QVERIFY(!w.toolbarHidden());
    // Back to reading, it may hide again.
    w.closeSettings();
    view->setFocus();
    w.autoHideToolbarNow();
    QVERIFY(w.toolbarHidden());
    w.setPreferences(Preferences());
  }

  void pageChangesApplyImmediatelyAndReset() {
    MainWindow w;
    w.resize(900, 700);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    w.openSettings();
    SettingsPage* page = w.settingsPage();
    QVERIFY(page);
    auto* themeChoice = page->findChild<QWidget*>(QStringLiteral("themeChoice"));
    auto* autoHide = page->findChild<ToggleSwitch*>(QStringLiteral("autoHideToggle"));
    auto* startup = page->findChild<ToggleSwitch*>(QStringLiteral("startupCheckToggle"));
    auto* language = page->findChild<SelectBox*>(QStringLiteral("languageChoice"));
    QVERIFY(themeChoice && autoHide && startup && language);
    QCOMPARE(themeChoice->accessibleName(), ui::tr("主题"));
    QCOMPARE(language->accessibleName(), ui::tr("界面语言"));
    QVERIFY(!autoHide->accessibleName().isEmpty());
    QVERIFY(!startup->accessibleName().isEmpty());
    auto* systemTile = page->findChild<QAbstractButton*>(QStringLiteral("themeTile0"));
    QVERIFY(systemTile->isChecked());
    QVERIFY(!autoHide->isChecked());
    QVERIFY(!startup->isChecked());

    // Keyboard: Right picks the next theme, applied at once.
    systemTile->setFocus();
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Right);
    QVERIFY(page->findChild<QAbstractButton*>(QStringLiteral("themeTile1"))->isChecked());
    QCOMPARE(w.preferences().theme, ThemeChoice::Light);
    QCOMPARE(theme::mode(), theme::Mode::Light);
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Right);
    QCOMPARE(w.preferences().theme, ThemeChoice::Dark);
    QVERIFY(theme::isDark());
    page->setCurrentCategory(SettingsPage::Interface);
    autoHide->setFocus();
    QTest::keyClick(autoHide, Qt::Key_Space);
    QVERIFY(w.preferences().autoHideToolbar);
    page->setCurrentCategory(SettingsPage::Updates);
    startup->click();
    QVERIFY(w.preferences().checkUpdatesAtStartup);

    // Language changes wait for a restart and say so.
    page->setCurrentCategory(SettingsPage::Interface);
    auto* hint = page->findChild<QLabel*>(QStringLiteral("languageHint"));
    QVERIFY(hint->isHidden());
    const bool english = ui_language::applied() == ui_language::Language::English;
    language->setCurrent(english ? 1 : 2);
    QCOMPARE(w.preferences().language, english ? LanguageChoice::Chinese : LanguageChoice::English);
    if (qEnvironmentVariable("VELLORA_LANG").isEmpty()) QVERIFY(!hint->isHidden());

    // Tab stays on the page, never reaching the hidden document.
    autoHide->setFocus();
    for (int i = 0; i < 20; ++i) {
      QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
      QVERIFY(page->isAncestorOf(QApplication::focusWidget()));
    }

    auto* reset = page->findChild<QPushButton*>(QStringLiteral("resetButton"));
    QVERIFY(reset->isVisible());
    // Restoring asks first: Cancel keeps every setting, the primary resets.
    const auto answer = [&w](const QString& label) {
      QTimer::singleShot(0, &w, [&w, label] {
        for (auto* dialog : w.findChildren<ModalDialog*>()) {
          if (!dialog->isVisible()) continue;
          for (auto* button : dialog->findChildren<QPushButton*>())
            if (button->text() == label) { button->click(); return; }
        }
      });
    };
    const Preferences before = w.preferences();
    answer(ui::tr("取消"));
    reset->click();
    QCOMPARE(w.preferences(), before);
    answer(ui::tr("恢复默认"));
    reset->click();
    QCOMPARE(w.preferences(), Preferences());
    QVERIFY(systemTile->isChecked());
    QVERIFY(!autoHide->isChecked());
    QVERIFY(!startup->isChecked());
    QCOMPARE(language->current(), 0);
    QVERIFY(hint->isHidden());
    QCOMPARE(theme::mode(), theme::Mode::System);
    w.closeSettings();
  }

  void themeChoiceRestylesOpenWidgets() {
    MainWindow w;
    w.resize(900, 700);
    w.show();
    w.openPath(guide_);
    waitIdle(w);
    Preferences dark;
    dark.theme = ThemeChoice::Dark;
    w.setPreferences(dark);
    QCoreApplication::processEvents();
    const QImage darkImage = w.grab().toImage();
    QCOMPARE(darkImage.pixelColor(w.width() / 2, w.height() - 20), theme::surface());
    Preferences light;
    light.theme = ThemeChoice::Light;
    w.setPreferences(light);
    QCoreApplication::processEvents();
    const QImage lightImage = w.grab().toImage();
    QCOMPARE(lightImage.pixelColor(w.width() / 2, w.height() - 20), theme::surface());
    QVERIFY(darkImage.pixelColor(w.width() / 2, w.height() - 20) !=
            lightImage.pixelColor(w.width() / 2, w.height() - 20));
  }

  // -------------------------------------------------------------- auto-hide

  void autoHideNeverHidesWhileSearchIsOpen() {
    MainWindow w;
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(900, 700), false, 50, true));
    Preferences prefs;
    prefs.autoHideToolbar = true;
    w.setPreferences(prefs);
    pointAtDocument(w);
    auto* view = w.findChild<DocumentView*>();
    view->setFocus();

    w.openSearchPanel(false);
    QVERIFY(w.findChild<SearchPanel*>()->isVisible());
    w.autoHideToolbarNow();
    QVERIFY(!w.toolbarHidden());
    view->verticalScrollBar()->setValue(view->verticalScrollBar()->value() + 200);
    QVERIFY(!w.toolbarHidden());
    QTest::qWait(2800);
    QVERIFY(!w.toolbarHidden());

    // Closing the search lets it hide again.
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    QTRY_VERIFY(!w.findChild<SearchPanel*>()->isVisible());
    view->setFocus();
    w.autoHideToolbarNow();
    QVERIFY(w.toolbarHidden());
    // Opening search shows the bar at once.
    w.openSearchPanel(false);
    QVERIFY(!w.toolbarHidden());
  }

  void autoHideHidesWhileReadingAndRevealsWithoutMovingTheDocument() {
    MainWindow w;
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(900, 700), false, 50, true));
    auto* view = w.findChild<DocumentView*>();
    auto* toolbar = w.findChild<Toolbar*>();
    view->setFocus();
    Preferences prefs;
    prefs.autoHideToolbar = true;
    w.setPreferences(prefs);
    pointAtDocument(w);
    shot(&w, QStringLiteral("topbar-shown"));
    QScrollBar* bar = view->verticalScrollBar();
    // Where the document's first pixel sits in the window: the text on screen.
    const auto textTop = [&] { return view->viewport()->mapTo(&w, QPoint(0, 0)).y() - bar->value(); };
    const int viewportTopShown = view->viewport()->mapTo(&w, QPoint(0, 0)).y();

    // Scrolling down hides it, and the document takes its space: nothing is
    // left behind, and the text does not jump.
    const int textBefore = textTop() - 120;
    bar->setValue(bar->value() + 120);
    QVERIFY(w.toolbarHidden());
    QCOMPARE(textTop(), textBefore);
    QTRY_VERIFY(!toolbar->isVisible());
    QCOMPARE(textTop(), textBefore);
    QVERIFY(view->viewport()->mapTo(&w, QPoint(0, 0)).y() < viewportTopShown);
    shot(&w, QStringLiteral("topbar-hidden"));
    // Scrolling back up shows it over the document; the text stays put.
    bar->setValue(bar->value() + 200);
    QVERIFY(w.toolbarHidden());
    const int textBeforeUp = textTop() + 40;
    bar->setValue(bar->value() - 40);
    QVERIFY(!w.toolbarHidden());
    QTRY_VERIFY(toolbar->isVisible());
    QCOMPARE(textTop(), textBeforeUp);
    // Pausing never hides it: only scrolling down does.
    QTest::qWait(3000);
    QVERIFY(!w.toolbarHidden());
    bar->setValue(bar->value() + 40);
    QVERIFY(w.toolbarHidden());
    // Alt shows it over the document; the text stays where it is.
    const int textHidden = textTop();
    QTest::keyClick(view, Qt::Key_Alt);
    QVERIFY(!w.toolbarHidden());
    QVERIFY(toolbar->isVisible());
    QCOMPARE(textTop(), textHidden);
    QTest::qWait(300);
    QCOMPARE(textTop(), textHidden);
    shot(&w, QStringLiteral("topbar-revealed"));
    // Scrolling down hides it again.
    bar->setValue(bar->value() + 40);
    QVERIFY(w.toolbarHidden());
    const int textHiddenAgain = textTop();
    // The pointer reaching the top edge shows it.
    QTRY_VERIFY(!toolbar->isVisible());
    auto* hotZone = w.findChild<QWidget*>(QStringLiteral("toolbarHotZone"));
    QVERIFY(hotZone && hotZone->isVisible());
    QCOMPARE(hotZone->mapTo(&w, QPoint(0, 0)).y(), w.centralWidget()->mapTo(&w, QPoint(0, 0)).y());
    QEvent enter(QEvent::Enter);
    QCoreApplication::sendEvent(hotZone, &enter);
    QVERIFY(!w.toolbarHidden());
    QCOMPARE(textTop(), textHiddenAgain);

    // Source mode never hides it.
    w.showSourceMode();
    waitIdle(w);
    w.autoHideToolbarNow();
    QVERIFY(!w.toolbarHidden());
    // ... and puts it back in its own place above the text.
    QTRY_VERIFY(toolbar->isVisible());
    auto* source = w.findChild<SourceView*>();
    QVERIFY(source->mapTo(&w, QPoint(0, 0)).y() >= toolbar->mapTo(&w, QPoint(0, toolbar->height())).y());

    // Turning the setting off shows the bar with no effect left behind.
    Preferences off;
    w.setPreferences(off);
    QVERIFY(!w.toolbarHidden());
    QTRY_VERIFY(toolbar->graphicsEffect() == nullptr);
  }

  void autoHideBarNeverCoversTheDockedSidebar() {
    MainWindow w;
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(1200, 760), false, 50, true));
    auto* view = w.findChild<DocumentView*>();
    auto* toolbar = w.findChild<Toolbar*>();
    auto* side = w.findChild<SidePanel*>();
    view->setFocus();
    Preferences prefs;
    prefs.autoHideToolbar = true;
    w.setPreferences(prefs);
    if (side->isHidden()) w.toggleSidebar();
    QVERIFY(side->isVisible() && !side->isFloating());
    view->setFocus();
    pointAtDocument(w);
    QTest::qWait(50);
    QAbstractButton* tab = nullptr;
    for (auto* button : side->findChildren<QAbstractButton*>(QStringLiteral("sideTab")))
      if (!tab || button->mapTo(&w, QPoint(0, 0)).y() < tab->mapTo(&w, QPoint(0, 0)).y()) tab = button;
    QVERIFY(tab);
    const auto tabTop = [&] { return tab->mapTo(&w, QPoint(0, 0)).y(); };
    const auto barBottom = [&] { return toolbar->mapTo(&w, QPoint(0, toolbar->height())).y(); };

    // Hidden: the sidebar takes the top too.
    QScrollBar* bar = view->verticalScrollBar();
    bar->setValue(bar->value() + 120);
    QVERIFY(w.toolbarHidden());
    QTRY_VERIFY(!toolbar->isVisible());
    const int tabHidden = tabTop();
    QVERIFY(tabHidden < toolbar->height());
    // Shown over the document (Alt here; the top edge works the same way):
    // the sidebar's tabs move below the bar, the document stays put.
    const int textTop = view->viewport()->mapTo(&w, QPoint(0, 0)).y() - bar->value();
    QTest::keyClick(view, Qt::Key_Alt);
    QVERIFY(!w.toolbarHidden());
    QTRY_VERIFY(tabTop() >= barBottom());
    QCOMPARE(view->viewport()->mapTo(&w, QPoint(0, 0)).y() - bar->value(), textTop);
    shot(&w, QStringLiteral("topbar-sidebar-revealed"));
    // Hidden again by scrolling down: the tabs go back up.
    bar->setValue(bar->value() + 60);
    QVERIFY(w.toolbarHidden());
    QTRY_COMPARE(tabTop(), tabHidden);
    // Opening the sidebar while the bar is shown puts it below the bar too.
    w.toggleSidebar();
    QVERIFY(side->isHidden());
    QTest::keyClick(view, Qt::Key_Alt);
    QVERIFY(!w.toolbarHidden());
    w.toggleSidebar();
    QVERIFY(side->isVisible());
    QTRY_VERIFY(tabTop() >= barBottom());
  }

  void autoHideNeverMakesTheTextJumpNearTheTop() {
    // The first hide scrolls the document by the bar's height. Near the top,
    // or in a short document, that scroll would be cut short, so the bar waits.
    MainWindow w;
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(1200, 700), false, 50, true));
    auto* view = w.findChild<DocumentView*>();
    auto* toolbar = w.findChild<Toolbar*>();
    view->setFocus();
    Preferences prefs;
    prefs.autoHideToolbar = true;
    w.setPreferences(prefs);
    pointAtDocument(w);
    QScrollBar* bar = view->verticalScrollBar();
    const auto textTop = [&] { return view->viewport()->mapTo(&w, QPoint(0, 0)).y() - bar->value(); };
    QVERIFY(toolbar->height() > 20);
    bar->setValue(20);
    const int before = textTop();
    QVERIFY(!w.toolbarHidden());
    w.autoHideToolbarNow();
    QVERIFY(!w.toolbarHidden());
    QCOMPARE(textTop(), before);
    // Further down it hides, and the text stays where it was.
    bar->setValue(toolbar->height() + 40);
    const int further = textTop();
    w.autoHideToolbarNow();
    QVERIFY(w.toolbarHidden());
    QCOMPARE(textTop(), further);
    // Scrolling back up near the top: the bar shows in its own place above
    // the text, never over the first lines, and the text does not jump.
    bar->setValue(10);
    const int nearTop = textTop();
    QVERIFY(!w.toolbarHidden());
    QTRY_VERIFY(toolbar->isVisible());
    QVERIFY(view->viewport()->mapTo(&w, QPoint(0, 0)).y() >= toolbar->mapTo(&w, QPoint(0, toolbar->height())).y());
    QCOMPARE(textTop(), nearTop);
    bar->setValue(0);
    QVERIFY(!w.toolbarHidden());
    QCOMPARE(textTop(), view->viewport()->mapTo(&w, QPoint(0, 0)).y());
    w.autoHideToolbarNow();
    QVERIFY(!w.toolbarHidden());

    // A document shorter than the window never hides the bar.
    const QString shortPath = files_.filePath(QStringLiteral("short.md"));
    write(shortPath, "# Short\n\nOne paragraph.\n");
    MainWindow small;
    small.resize(1200, 700);
    small.show();
    QVERIFY(QTest::qWaitForWindowExposed(&small));
    small.openPath(shortPath);
    waitIdle(small);
    small.setPreferences(prefs);
    pointAtDocument(small);
    auto* shortView = small.findChild<DocumentView*>();
    QCOMPARE(shortView->verticalScrollBar()->maximum(), 0);
    const int shortTop = shortView->viewport()->mapTo(&small, QPoint(0, 0)).y();
    small.autoHideToolbarNow();
    QVERIFY(!small.toolbarHidden());
    QCOMPARE(shortView->viewport()->mapTo(&small, QPoint(0, 0)).y(), shortTop);

    // A slightly longer document whose maximum is between 1x and 2x the bar's
    // height: scrolling to the bottom stays at the bottom without bouncing or
    // flickering the bar.
    const QString mediumPath = files_.filePath(QStringLiteral("just_over_one_page.md"));
    QString mediumText = QStringLiteral("# Just Over One Page\n\n");
    for (int i = 0; i < 16; ++i) mediumText += QStringLiteral("Paragraph %1 with a few words to fill a line.\n\n").arg(i);
    write(mediumPath, mediumText.toUtf8());
    MainWindow med;
    med.resize(1100, 700);
    med.show();
    QVERIFY(QTest::qWaitForWindowExposed(&med));
    med.openPath(mediumPath);
    waitIdle(med);
    med.setPreferences(prefs);
    pointAtDocument(med);
    auto* medView = med.findChild<DocumentView*>();
    auto* medToolbar = med.findChild<Toolbar*>();
    QScrollBar* medBar = medView->verticalScrollBar();
    const int barH = medToolbar->height();
    // Adjust window height so maximum sits strictly between barH and 2 * barH.
    const int desiredMax = barH + barH / 2;
    const int deltaH = medBar->maximum() - desiredMax;
    med.resize(1100, qMax(420, med.height() + deltaH));
    QCoreApplication::processEvents();
    QTRY_VERIFY(medBar->maximum() > barH && medBar->maximum() < 2 * barH);
    const int targetBottom = medBar->maximum();
    medBar->setValue(targetBottom);
    QCoreApplication::processEvents();
    QCOMPARE(medBar->value(), targetBottom);
    QVERIFY(!med.toolbarHidden());
    QVERIFY(medToolbar->isVisible());

    // Scrolling straight to the bottom of a document tall enough to hide the
    // bar (>= 2x barH): hides once, stays at the bottom (no double-shift or
    // bounce back), and keeps the text at the same screen position.
    med.resize(1100, qMax(420, med.height() - barH - 24));
    QCoreApplication::processEvents();
    QTRY_VERIFY(medBar->maximum() >= 2 * barH);
    medBar->setValue(0);
    QCoreApplication::processEvents();
    const int tallBottom = medBar->maximum();
    const int textTopBeforeHide = medView->viewport()->mapTo(&med, QPoint(0, 0)).y() - tallBottom;
    medBar->setValue(tallBottom);
    QCoreApplication::processEvents();
    QVERIFY(med.toolbarHidden());
    QCOMPARE(medBar->value(), medBar->maximum());
    QCOMPARE(medView->viewport()->mapTo(&med, QPoint(0, 0)).y() - medBar->value(), textTopBeforeHide);
  }

  // The tab strip stays right below the bar in every state: at the top while
  // the bar is gone, below the bar while it floats over the document, below
  // it in its place again; the text never moves on screen.
  void autoHideKeepsTheTabStripRightBelowTheBar() {
    MainWindow w;
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(1200, 760), false, 50, true));
    auto* view = w.findChild<DocumentView*>();
    auto* toolbar = w.findChild<Toolbar*>();
    auto* side = w.findChild<SidePanel*>();
    auto* strip = w.findChild<TabStrip*>();
    QWidget* central = w.centralWidget();
    view->setFocus();
    Preferences prefs;
    prefs.autoHideToolbar = true;
    w.setPreferences(prefs);
    pointAtDocument(w);
    const auto top = [&](QWidget* widget) { return widget->mapTo(central, QPoint(0, 0)).y(); };
    QScrollBar* bar = view->verticalScrollBar();
    const auto textTop = [&] { return view->viewport()->mapTo(&w, QPoint(0, 0)).y() - bar->value(); };
    const auto stripSpansTheColumn = [&] {
      return strip->x() == 0 && strip->width() == strip->parentWidget()->width() &&
             strip->parentWidget()->isAncestorOf(view);
    };
    QVERIFY(strip->isVisible());
    QCOMPARE(top(toolbar), 0);
    QCOMPARE(top(strip), toolbar->height());
    // Hidden: the strip is at the top, the text where it was.
    bar->setValue(toolbar->height() + 120);
    const int beforeHide = textTop();
    w.autoHideToolbarNow();
    QVERIFY(w.toolbarHidden());
    QCOMPARE(textTop(), beforeHide);
    QTRY_VERIFY(!toolbar->isVisible());
    QVERIFY(strip->isVisible());
    QCOMPARE(top(strip), 0);
    QVERIFY(stripSpansTheColumn());
    QCOMPARE(textTop(), beforeHide);
    // Shown over the document (Alt): the bar at the top, the strip right below
    // it, neither over the other.
    QTest::keyClick(view, Qt::Key_Alt);
    QVERIFY(!w.toolbarHidden());
    QTRY_VERIFY(toolbar->isVisible());
    QTRY_COMPARE(top(toolbar), 0);
    QTRY_COMPARE(top(strip), toolbar->height());
    QVERIFY(stripSpansTheColumn());
    QCOMPARE(textTop(), beforeHide);
    // The docked sidebar starts at the bar's lower edge, level with the strip,
    // and the strip keeps to the document column.
    if (side->isHidden()) w.toggleSidebar();
    QVERIFY(side->isVisible() && !side->isFloating());
    QAbstractButton* tab = nullptr;
    for (auto* button : side->findChildren<QAbstractButton*>(QStringLiteral("sideTab")))
      if (!tab || button->mapTo(&w, QPoint(0, 0)).y() < tab->mapTo(&w, QPoint(0, 0)).y()) tab = button;
    QVERIFY(tab);
    QTRY_VERIFY(top(tab) >= toolbar->height());
    QVERIFY2(top(tab) < toolbar->height() + strip->height(), qPrintable(QString::number(top(tab))));
    QTRY_VERIFY(stripSpansTheColumn());
    QTRY_COMPARE(top(strip), toolbar->height());
    // Back near the top: both in their places, still in that order.
    bar->setValue(10);
    const int nearTop = textTop();
    QVERIFY(!w.toolbarHidden());
    QTRY_COMPARE(top(toolbar), 0);
    QTRY_COMPARE(top(strip), toolbar->height());
    QCOMPARE(textTop(), nearTop);
    shot(&w, QStringLiteral("topbar-tabstrip-docked"));
  }

  void autoHideBarNeverCoversTheFloatingSidebar() {
    // Narrow windows float the sidebar over the document; it follows the
    // bar the same way, and the bar keeps hiding while it is open.
    MainWindow w;
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(900, 700), false, 50, true));
    auto* view = w.findChild<DocumentView*>();
    auto* toolbar = w.findChild<Toolbar*>();
    auto* side = w.findChild<SidePanel*>();
    view->setFocus();
    Preferences prefs;
    prefs.autoHideToolbar = true;
    w.setPreferences(prefs);
    pointAtDocument(w);
    const auto sideTop = [&] { return side->mapTo(&w, QPoint(0, 0)).y(); };
    const auto barBottom = [&] { return toolbar->mapTo(&w, QPoint(0, toolbar->height())).y(); };
    QScrollBar* bar = view->verticalScrollBar();
    bar->setValue(bar->value() + 120);
    QVERIFY(w.toolbarHidden());
    QTRY_VERIFY(!toolbar->isVisible());
    // Opened while the bar is hidden: it takes the top.
    if (side->isHidden()) w.toggleSidebar();
    QVERIFY(side->isVisible() && side->isFloating());
    QVERIFY(w.toolbarHidden());
    const int topHidden = sideTop();
    QVERIFY(topHidden < toolbar->height());
    // The bar shows: the sidebar moves below it at once.
    w.revealToolbar();
    QVERIFY(!w.toolbarHidden());
    QVERIFY(sideTop() >= barBottom());
    shot(&w, QStringLiteral("topbar-floating-sidebar-revealed"));
    // It still hides while the sidebar is open, and the sidebar goes back up.
    w.autoHideToolbarNow();
    QVERIFY(w.toolbarHidden());
    QTRY_COMPARE(sideTop(), topHidden);
  }

  void autoHideWaitsForUnsavedChangesAndComposition() {
    MainWindow w;
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(900, 700), false, 50, true));
    Preferences prefs;
    prefs.autoHideToolbar = true;
    w.setPreferences(prefs);
    pointAtDocument(w);
    auto* view = w.findChild<DocumentView*>();
    view->setFocus();
    view->verticalScrollBar()->setValue(200);  // away from the top
    // Clean and idle: it may hide.
    w.autoHideToolbarNow();
    QVERIFY(w.toolbarHidden());
    w.revealToolbar();
    // IME composition in progress.
    QInputMethodEvent preedit(QStringLiteral("zhong"), {});
    QCoreApplication::sendEvent(view, &preedit);
    if (view->isComposing()) {
      w.autoHideToolbarNow();
      QVERIFY(!w.toolbarHidden());
      QInputMethodEvent commit;
      commit.setCommitString(QString());
      QCoreApplication::sendEvent(view, &commit);
    }
    // Unsaved changes keep the bar (and its unsaved marker) on screen.
    QTest::keyClicks(view, QStringLiteral("x"));
    QCoreApplication::processEvents();
    w.autoHideToolbarNow();
    QVERIFY(!w.toolbarHidden());
  }

  // -------------------------------------------------- text size, width, last file

  void textSizeScalesDocumentAndSourceAndKeepsThePlace() {
    MainWindow w;
    w.restoreWorkspace();
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(1100, 700), false, 50, true));
    auto* view = w.findChild<DocumentView*>();
    auto* source = w.findChild<SourceView*>();
    QCOMPARE(view->document()->defaultFont().pixelSize(), 16);
    view->verticalScrollBar()->setValue(view->verticalScrollBar()->maximum() / 2);
    const int heading = view->currentHeadingIndex();
    const QJsonObject before = view->readingAnchor();
    const int heightBefore = qRound(view->document()->size().height());
    Preferences prefs;
    prefs.textSize = TextSize::Larger;
    w.setPreferences(prefs);
    QCOMPARE(theme::textScale(), 1.25);
    QCOMPARE(view->document()->defaultFont().pixelSize(), 20);
    QCOMPARE(source->font().pixelSize(), qRound(14 * 1.25));
    // Taller lines, and the same paragraph still at the top of the view.
    QVERIFY(qRound(view->document()->size().height()) > heightBefore);
    QCOMPARE(view->currentHeadingIndex(), heading);
    QCOMPARE(view->readingAnchor().value("source").toString(), before.value("source").toString());
    // Stored, and read back by the next window.
    {
      QSettings settings;
      QCOMPARE(settings.value(QStringLiteral("appearance/textSize")).toString(), QStringLiteral("larger"));
    }
    prefs.textSize = TextSize::Small;
    w.setPreferences(prefs);
    QCOMPARE(view->document()->defaultFont().pixelSize(), 14);
    w.setPreferences(Preferences());
    QCOMPARE(view->document()->defaultFont().pixelSize(), 16);
    QSettings settings;
    QVERIFY(!settings.contains(QStringLiteral("appearance/textSize")));
  }

  void sizeAndWidthChangesAtTheTopStayAtTheTop() {
    MainWindow w;
    w.restoreWorkspace();
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(1400, 760), false, 50, true));
    auto* view = w.findChild<DocumentView*>();
    QCOMPARE(view->verticalScrollBar()->value(), 0);
    Preferences prefs;
    prefs.textSize = TextSize::Larger;
    w.setPreferences(prefs);
    QCOMPARE(view->verticalScrollBar()->value(), 0);
    prefs.readingWidth = ReadingWidth::Narrow;
    w.setPreferences(prefs);
    QCOMPARE(view->verticalScrollBar()->value(), 0);
    w.setPreferences(Preferences());
    QCOMPARE(view->verticalScrollBar()->value(), 0);
  }

  void textSizeWaitsForUnsavedEditsInTheReadingView() {
    const QString path = files_.filePath(QStringLiteral("edit-size.md"));
    write(path, "# Edit\n\nSome text.\n");
    MainWindow w;
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, path, QSize(900, 700), false, 50, true));
    auto* view = w.findChild<DocumentView*>();
    view->setFocus();
    QTest::keyClicks(view, QStringLiteral("x"));
    QCoreApplication::processEvents();
    QVERIFY(view->hasPendingEdits());
    Preferences prefs;
    prefs.textSize = TextSize::Large;
    w.setPreferences(prefs);
    // The edit is not thrown away by a new layout.
    QVERIFY(view->hasPendingEdits());
    QVERIFY(view->document()->toPlainText().contains(QLatin1Char('x')));
    QCOMPARE(view->document()->defaultFont().pixelSize(), 16);
    // Saving applies the size, with the saved text.
    QTest::keySequence(view, QKeySequence::Save);
    QTRY_COMPARE(view->document()->defaultFont().pixelSize(), 18);
    QFile saved(path);
    QVERIFY(saved.open(QIODevice::ReadOnly));
    QVERIFY(saved.readAll().contains("x"));
    QVERIFY(view->document()->toPlainText().contains(QLatin1Char('x')));
    w.setPreferences(Preferences());
  }

  void readingWidthChangesTheColumnAndKeepsThePlace() {
    MainWindow w;
    w.restoreWorkspace();
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(1400, 760), false, 50, true));
    auto* view = w.findChild<DocumentView*>();
    const qreal standard = view->document()->textWidth();
    QCOMPARE(qRound(standard), 800 - 2 * theme::documentPaddingInline());
    view->verticalScrollBar()->setValue(view->verticalScrollBar()->maximum() / 2);
    const QString reading = view->readingAnchor().value("source").toString();
    Preferences prefs;
    prefs.readingWidth = ReadingWidth::Wide;
    w.setPreferences(prefs);
    QCOMPARE(qRound(view->document()->textWidth()), 1000 - 2 * theme::documentPaddingInline());
    QCOMPARE(view->readingAnchor().value("source").toString(), reading);
    prefs.readingWidth = ReadingWidth::Narrow;
    w.setPreferences(prefs);
    QCOMPARE(qRound(view->document()->textWidth()), 680 - 2 * theme::documentPaddingInline());
    // The source view follows at once too, without a window resize.
    w.findChild<Toolbar*>()->modeSwitch()->setCurrent(1, false);
    waitIdle(w);
    auto* source = w.findChild<SourceView*>();
    QTRY_VERIFY(source->isVisible());
    const int narrowColumn = source->viewport()->width();
    prefs.readingWidth = ReadingWidth::Wide;
    w.setPreferences(prefs);
    QCOMPARE(source->viewport()->width() - narrowColumn, 1000 - 680);
    prefs.readingWidth = ReadingWidth::Narrow;
    w.setPreferences(prefs);
    QCOMPARE(source->viewport()->width(), narrowColumn);
    w.findChild<Toolbar*>()->modeSwitch()->setCurrent(0, false);
    waitIdle(w);
    {
      QSettings settings;
      QCOMPARE(settings.value(QStringLiteral("appearance/readingWidth")).toString(), QStringLiteral("narrow"));
    }
    // A window narrower than the column still fits the window.
    w.resize(600, 700);
    QTRY_VERIFY(view->document()->textWidth() < 600);
    w.setPreferences(Preferences());
    QSettings settings;
    QVERIFY(!settings.contains(QStringLiteral("appearance/readingWidth")));
  }

  void restoreLastFileReopensItOnlyWhileOn() {
    const QString path = files_.filePath(QStringLiteral("last.md"));
    write(path, "# Last\n\nReopened.\n");
    {
      // Off (the default): nothing about the open file is stored.
      MainWindow w;
      w.restoreWorkspace();
      VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, path, {}, false, 50));
      w.close();
      QSettings settings;
      QVERIFY(!settings.contains(QStringLiteral("session/lastFile")));
    }
    {
      MainWindow w;
      w.restoreWorkspace();
      QVERIFY(!w.openLastFile());
      Preferences prefs;
      prefs.restoreLastFile = true;
      w.setPreferences(prefs);
      w.show();
      w.openPath(path);
      waitIdle(w);
      QSettings settings;
      QCOMPARE(QFileInfo(app_settings::loadLastFile(settings)).canonicalFilePath(),
               QFileInfo(path).canonicalFilePath());
    }
    {
      MainWindow w;
      w.restoreWorkspace();
      w.show();
      QVERIFY(w.openLastFile());
      waitIdle(w);
      QCOMPARE(QFileInfo(w.documentPath()).canonicalFilePath(), QFileInfo(path).canonicalFilePath());
      // Turning it off forgets the file.
      w.setPreferences(Preferences());
      QSettings settings;
      QVERIFY(!settings.contains(QStringLiteral("session/lastFile")));
      QVERIFY(!settings.contains(QStringLiteral("session/restoreLastFile")));
    }
    {
      // A file that is gone is skipped quietly.
      Preferences prefs;
      prefs.restoreLastFile = true;
      QSettings settings;
      app_settings::savePreferences(settings, prefs);
      app_settings::saveLastFile(settings, files_.filePath(QStringLiteral("gone.md")));
    }
    MainWindow w;
    w.restoreWorkspace();
    QVERIFY(!w.openLastFile());
    QVERIFY(w.documentPath().isEmpty());
  }

  // -------------------------------------------------------------- screenshots

  // Every category of `page` fits: no clipped text, nothing overflowing.
  QStringList pageProblems(SettingsPage* page) {
    QStringList problems;
    const auto before = page->currentCategory();
    const bool list = page->showingCategoryList();
    for (int i = 0; i < SettingsPage::CategoryCount; ++i) {
      page->setCurrentCategory(static_cast<SettingsPage::Category>(i));
      QCoreApplication::processEvents();
      for (const QString& problem : clipped(page))
        problems << page->categoryList()->item(i)->text() + QStringLiteral(": ") + problem;
    }
    page->setCurrentCategory(before);
    if (list) page->showCategoryList();
    QCoreApplication::processEvents();
    if (list) problems << clipped(page);
    return problems;
  }

  // Multi-option settings are same-width dropdowns that line up down the
  // card; they open from the mouse or the keyboard, check the current option
  // and never draw a coloured focus ring.
  void choicesAreAlignedDropdowns() {
    MainWindow w;
    w.resize(1100, 760);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    w.openSettings();
    SettingsPage* page = w.settingsPage();
    page->setCurrentCategory(SettingsPage::Editing);
    QTest::qWait(50);
    QList<SelectBox*> selects;
    for (const char* name : {"autoSaveChoice", "autoSaveDelayChoice", "externalChangeChoice", "defaultViewChoice"}) {
      auto* select = page->findChild<SelectBox*>(QLatin1String(name));
      QVERIFY2(select, name);
      selects << select;
    }
    const int right = selects[0]->mapTo(page, QPoint(selects[0]->width(), 0)).x();
    for (SelectBox* select : selects) {
      QCOMPARE(select->width(), selects[0]->width());
      QCOMPARE(select->mapTo(page, QPoint(select->width(), 0)).x(), right);
    }

    SelectBox* autoSave = selects[0];
    const int before = autoSave->current();
    QSignalSpy changed(autoSave, &SelectBox::currentChanged);
    autoSave->setFocus(Qt::TabFocusReason);
    QTest::keyClick(autoSave, Qt::Key_Space);
    QTRY_VERIFY(autoSave->isOpen());
    QWidget* menu = autoSave->popup();
    QVERIFY(menu && !menu->isWindow() && menu->hasFocus());
    QTest::keyClick(menu, Qt::Key_Down);
    QTest::keyClick(menu, Qt::Key_Return);
    QTRY_VERIFY(!autoSave->isOpen());
    QCOMPARE(changed.count(), 1);
    QCOMPARE(autoSave->current(), (before + 1) % autoSave->count());
    QCOMPARE(static_cast<int>(w.preferences().autoSave), autoSave->current());
    QCOMPARE(autoSave->text(), autoSave->label(autoSave->current()));

    // Esc closes without changing anything; a click picks an option.
    QTest::mouseClick(autoSave, Qt::LeftButton);
    QTRY_VERIFY(autoSave->isOpen());
    QTest::keyClick(autoSave->popup(), Qt::Key_Escape);
    QTRY_VERIFY(!autoSave->isOpen());
    QCOMPARE(changed.count(), 1);
    QTest::mouseClick(autoSave, Qt::LeftButton);
    QTRY_VERIFY(autoSave->isOpen());
    menu = autoSave->popup();
    // Rows start 4 px in (no shadow margin any more) and are 33 px apart.
    QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier, QPoint(40, 4 + 16));
    QTRY_VERIFY(!autoSave->isOpen());
    QCOMPARE(autoSave->current(), 0);

    // The same through the window, the way a real click arrives: the press
    // must stay with the menu rather than reach the window and close it.
    QTest::mouseClick(autoSave, Qt::LeftButton);
    QTRY_VERIFY(autoSave->isOpen());
    menu = autoSave->popup();
    const QPoint second = menu->mapTo(&w, QPoint(40, 4 + 33 + 16));
    QTest::mouseClick(w.windowHandle(), Qt::LeftButton, Qt::NoModifier, second);
    QTRY_VERIFY(!autoSave->isOpen());
    QCOMPARE(autoSave->current(), 1);
    QCOMPARE(static_cast<int>(w.preferences().autoSave), 1);

    // Focus is drawn without the blue focus colour. Only the edge is checked,
    // where a ring would be: subpixel-antialiased text can carry blue fringes.
    autoSave->setFocus(Qt::TabFocusReason);
    QImage image(autoSave->size() * 2, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(2);
    image.fill(Qt::transparent);
    autoSave->render(&image);
    const QColor ring = theme::focusRing();
    for (int y = 0; y < image.height(); ++y)
      for (int x = 0; x < image.width(); ++x) {
        const int edge = qMin(qMin(x, image.width() - 1 - x), qMin(y, image.height() - 1 - y));
        if (edge >= 6) continue;
        const QColor c = image.pixelColor(x, y);
        QVERIFY2(!(qAbs(c.red() - ring.red()) < 24 && qAbs(c.green() - ring.green()) < 24 &&
                   qAbs(c.blue() - ring.blue()) < 24 && c.alpha() > 128),
                 "focus ring colour drawn");
      }

    // Closing settings with the menu open (a shortcut, the top bar) takes the
    // menu with it rather than leaving it over the document.
    autoSave->setFocus(Qt::TabFocusReason);
    QTest::keyClick(autoSave, Qt::Key_Down);
    QTRY_VERIFY(autoSave->isOpen());
    QPointer<QWidget> open = autoSave->popup();
    w.closeSettings();
    QTRY_VERIFY(!open);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QTest::qWait(20);
  }

  // The appearance page has one preview canvas: text size and reading width
  // both feed it, the value label names the current settings, and switching
  // either one changes that same preview.
  void appearancePreviewUsesOneCanvasForBothSettings() {
    MainWindow w;
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(1100, 900), false, 50, true));
    w.openSettings();
    SettingsPage* page = w.settingsPage();
    QVERIFY(page);
    page->setCurrentCategory(SettingsPage::Appearance);
    QCoreApplication::processEvents();
    QTest::qWait(300);  // let the page come in before measuring and grabbing it

    auto* meta = page->findChild<QLabel*>(QStringLiteral("previewMeta"));
    auto* canvas = page->findChild<QWidget*>(QStringLiteral("readingPreview"));
    auto* size = page->findChild<SelectBox*>(QStringLiteral("textSizeChoice"));
    auto* width = page->findChild<SelectBox*>(QStringLiteral("readingWidthChoice"));
    QVERIFY(meta && canvas && size && width);
    // Both the first row and the row with a divider include their padding in 48px.
    QCOMPARE(size->parentWidget()->height(), 48);
    QCOMPARE(width->parentWidget()->height(), 48);
    QVERIFY(!page->findChild<QLabel*>(QStringLiteral("previewText")));
    QVERIFY(canvas->isVisible());
    QCOMPARE(meta->text(), QStringLiteral("16 px · 800 px"));
    shot(&w, QStringLiteral("appearance-preview"));

    const int canvasWidth = canvas->width();
    const int defaultHeight = canvas->height();
    size->setCurrent(3);  // Larger
    QTRY_COMPARE(meta->text(), QStringLiteral("20 px · 800 px"));
    QCOMPARE(canvas->width(), canvasWidth);

    width->setCurrent(0);  // Narrow
    QTRY_COMPARE(meta->text(), QStringLiteral("20 px · 680 px"));
    QCOMPARE(canvas->width(), canvasWidth);
    QVERIFY2(canvas->height() > defaultHeight, "the larger text and narrower column need more lines");
    QTest::qWait(100);
    shot(&w, QStringLiteral("appearance-preview-large-narrow"));

    // The painted paragraph is still exposed to assistive technology.
    QVERIFY(!canvas->accessibleName().isEmpty());
    QVERIFY(!canvas->accessibleDescription().isEmpty());
    QVERIFY2(clipped(page).isEmpty(), qPrintable(clipped(page).join(QLatin1Char('\n'))));

    // A narrow settings column with Larger + Narrow wraps tighter and keeps
    // painted text clipped inside the reading column, leaving outer margins clean.
    Preferences narrowPrefs;
    narrowPrefs.textSize = TextSize::Larger;
    narrowPrefs.readingWidth = ReadingWidth::Narrow;
    SettingsPage narrowPage(narrowPrefs);
    narrowPage.resize(300, 700);
    narrowPage.show();
    narrowPage.setCurrentCategory(SettingsPage::Appearance);
    QCoreApplication::processEvents();
    auto* narrowCanvas = narrowPage.findChild<QWidget*>(QStringLiteral("readingPreview"));
    QVERIFY(narrowCanvas);
    QTRY_VERIFY(narrowCanvas->width() > 0 && narrowCanvas->width() < canvasWidth);
    QTRY_VERIFY2(narrowCanvas->height() > canvas->height(), "narrower canvas wraps into more lines");
    QCoreApplication::processEvents();
    const QImage narrowShot = narrowCanvas->grab().toImage().convertToFormat(QImage::Format_ARGB32);
    const qreal dpr = narrowShot.devicePixelRatio();
    const int columnPx = qRound(680.0 * (narrowCanvas->width() / 1000.0) * dpr);
    const int leftMarginPx = qMax(0, (narrowShot.width() - columnPx) / 2 - qCeil(4 * dpr));
    const int rightStartPx = qMin(narrowShot.width(), (narrowShot.width() + columnPx) / 2 + qCeil(4 * dpr));
    QVERIFY(leftMarginPx > qCeil(6 * dpr) && rightStartPx < narrowShot.width() - qCeil(6 * dpr));
    const QRgb marginColor = narrowShot.pixel(qCeil(4 * dpr), narrowShot.height() / 2);
    for (int y = qCeil(6 * dpr); y < narrowShot.height() - qCeil(6 * dpr); y += 2) {
      QCOMPARE(narrowShot.pixel(leftMarginPx - 1, y), marginColor);
      QCOMPARE(narrowShot.pixel(rightStartPx, y), marginColor);
    }
  }

  // At 150 % the open menu's rows (33 px apart, half a device pixel) keep
  // hard edges: down a column between the label and the check every device
  // row is the card or the highlight, never a half-tone of the two, for each
  // row highlighted and with the menu on a whole or half device pixel.
  void selectMenuRowsSitOnWholeDevicePixels() {
    MainWindow w;
    w.resize(1100, 760);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    w.openSettings();
    SettingsPage* page = w.settingsPage();
    page->setCurrentCategory(SettingsPage::Editing);
    QTest::qWait(50);
    auto* select = page->findChild<SelectBox*>(QStringLiteral("autoSaveChoice"));
    QVERIFY(select);
    QTest::mouseClick(select, Qt::LeftButton);
    QTRY_VERIFY(select->isOpen());
    QWidget* menu = select->popup();
    QVERIFY(menu);
    QTest::qWait(500);  // the entrance (fade and slide) has finished
    constexpr int kPad = 4, kRow = 32;
    const qreal ratio = 1.5;
    const int x = menu->width() - 28;  // right of every label, left of the check
    auto closeTo = [](QRgb a, QRgb b) {
      return qAbs(qRed(a) - qRed(b)) + qAbs(qGreen(a) - qGreen(b)) + qAbs(qBlue(a) - qBlue(b)) <= 3;
    };
    for (int hovered = 0; hovered < select->count(); ++hovered) {
      QTest::mouseMove(menu, QPoint(x, kPad + hovered * (kRow + 1) + kRow / 2));
      QCoreApplication::processEvents();
      for (int shift : {0, 1}) {
        QImage image((QSizeF(menu->size() + QSize(0, shift)) * ratio).toSize(), QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(ratio);
        image.fill(Qt::white);
        menu->render(&image, QPoint(0, shift));
        const int dx = int(x * ratio);
        const int top = int((shift + kPad) * ratio), bottom = int((shift + menu->height() - kPad) * ratio);
        const QRgb hover = image.pixel(dx, int((shift + kPad + hovered * (kRow + 1) + kRow / 2) * ratio));
        const int other = hovered == 0 ? 1 : 0;
        const QRgb card = image.pixel(dx, int((shift + kPad + other * (kRow + 1) + kRow / 2) * ratio));
        QVERIFY2(!closeTo(hover, card), "highlight not drawn");
        for (int y = top; y < bottom; ++y) {
          const QRgb p = image.pixel(dx, y);
          QVERIFY2(closeTo(p, hover) || closeTo(p, card),
                   qPrintable(QStringLiteral("row %1 shift %2: device row %3 is a half-tone (#%4; card #%5, highlight #%6)")
                                  .arg(hovered).arg(shift).arg(y).arg(p & 0xffffff, 6, 16, QChar('0'))
                                  .arg(card & 0xffffff, 6, 16, QChar('0')).arg(hover & 0xffffff, 6, 16, QChar('0'))));
        }
      }
    }
    QTest::keyClick(menu, Qt::Key_Escape);
    QTRY_VERIFY(!select->isOpen());
  }

  void pageTextFitsInBothLanguagesThemesAndWidths() {
    const QStringList languages{QStringLiteral("zh"), QStringLiteral("en")};
    for (const QString& tag : languages) {
      QVERIFY(ui_language::apply(*qApp, tag == QStringLiteral("en") ? ui_language::Language::English
                                                                    : ui_language::Language::Chinese));
      for (const auto mode : {theme::Mode::Light, theme::Mode::Dark}) {
        theme::setMode(mode);
        const QString name = QStringLiteral("settings-page-%1-%2")
                                 .arg(tag, mode == theme::Mode::Dark ? QStringLiteral("dark")
                                                                     : QStringLiteral("light"));
        MainWindow w;
        VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(900, 640), false, 50, true));
        w.openSettings();
        SettingsPage* page = w.settingsPage();
        QVERIFY(page);
        page->setUpdateState(SettingsPage::UpdateState::NewVersion, QStringLiteral("0.3.0"),
                             update_check::releasesPage());
        QCoreApplication::processEvents();

        // Wide: list beside the category.
        QVERIFY(page->isWide());
        QStringList problems = pageProblems(page);
        QVERIFY2(problems.isEmpty(), qPrintable(name + QStringLiteral(" wide: ") + problems.join(QStringLiteral("; "))));
        page->setCurrentCategory(SettingsPage::Appearance);
        shot(&w, name + QStringLiteral("-wide-appearance"));
        page->setCurrentCategory(SettingsPage::Interface);
        page->categoryList()->setFocus();
        shot(&w, name + QStringLiteral("-wide"));
        page->setCurrentCategory(SettingsPage::Updates);
        shot(&w, name + QStringLiteral("-wide-updates"));
        page->setCurrentCategory(SettingsPage::Editing);
        shot(&w, name + QStringLiteral("-wide-editing"));

        // Narrow at the window's minimum width, and narrower still (480 px,
        // below what the window allows) to show the layout holds.
        for (const int width : {640, 480}) {
          if (width < w.minimumWidth()) w.setMinimumWidth(width);
          w.resize(width, 640);
          QTRY_VERIFY(!page->isWide());
          QTRY_COMPARE(page->width(), width);
          page->setCurrentCategory(SettingsPage::Appearance, false);
          page->showCategoryList();
          QCoreApplication::processEvents();
          problems = pageProblems(page);
          QVERIFY2(problems.isEmpty(), qPrintable(name + QStringLiteral(" %1: ").arg(width) +
                                                  problems.join(QStringLiteral("; "))));
          const QString suffix = QStringLiteral("-narrow%1").arg(width == 480 ? QStringLiteral("480") : QString());
          shot(&w, name + suffix + QStringLiteral("-list"));
          page->setCurrentCategory(SettingsPage::Appearance);
          QCoreApplication::processEvents();
          shot(&w, name + suffix + QStringLiteral("-appearance"));
          page->setCurrentCategory(SettingsPage::Interface);
          QCoreApplication::processEvents();
          shot(&w, name + suffix + QStringLiteral("-interface"));
          page->setCurrentCategory(SettingsPage::About);
          QCoreApplication::processEvents();
          shot(&w, name + suffix + QStringLiteral("-about"));
        }
        // A short window: the category scrolls instead of clipping.
        w.resize(640, 400);
        page->setCurrentCategory(SettingsPage::Updates);
        QCoreApplication::processEvents();
        QTest::qWait(30);
        problems = pageProblems(page);
        QVERIFY2(problems.isEmpty(), qPrintable(name + QStringLiteral(" short: ") + problems.join(QStringLiteral("; "))));
        w.closeSettings();
        // The notice a startup check shows for a newer version.
        if (mode == theme::Mode::Light) {
          w.resize(900, 640);
          QCoreApplication::processEvents();
          auto* notice = new UpdateNotice(w.findChild<DocumentView*>()->parentWidget(),
                                          QStringLiteral("0.3.0"), update_check::releasesPage());
          notice->show();
          notice->place();
          QVERIFY2(clipped(notice).isEmpty(), qPrintable(clipped(notice).join(QStringLiteral("; "))));
          shot(&w, QStringLiteral("update-notice-") + tag);
          delete notice;
        }
      }
    }
    theme::setMode(theme::Mode::System);
    ui_language::apply(*qApp, ui_language::Language::Chinese);
  }
  // -------------------------------------------------------------- 0.2.2

  void networkImagesAreOffByDefaultAndPersist() {
    clearStore();
    QSettings settings;
    QVERIFY(!app_settings::loadPreferences(settings).showNetworkImages);
    Preferences on;
    on.showNetworkImages = true;
    app_settings::savePreferences(settings, on);
    QCOMPARE(settings.value(QStringLiteral("appearance/networkImages")).toBool(), true);
    QVERIFY(app_settings::loadPreferences(settings).showNetworkImages);
    app_settings::savePreferences(settings, Preferences());
    QVERIFY(!settings.contains(QStringLiteral("appearance/networkImages")));
    SettingsPage page(Preferences{});
    auto* toggle = page.findChild<ToggleSwitch*>(QStringLiteral("networkImagesToggle"));
    QVERIFY(toggle);
    QVERIFY(!toggle->isChecked());
    QSignalSpy changed(&page, &SettingsPage::preferencesChanged);
    toggle->click();
    QCOMPARE(changed.count(), 1);
    QVERIFY(page.preferences().showNetworkImages);
  }

  // Line spacing, the Chinese first-line indent, the source tab width and
  // wrapping, and the PNG scale: stored only when changed, shown on the
  // settings page, and applied to the open document and source view at once.
  void layoutAndExportChoicesPersistAndApply() {
    clearStore();
    QSettings settings;
    const Preferences defaults = app_settings::loadPreferences(settings);
    QCOMPARE(defaults.lineSpacing, app_settings::LineSpacing::Standard);
    QVERIFY(defaults.chineseIndent);
    QCOMPARE(defaults.sourceTabWidth, app_settings::SourceTabWidth::Two);
    QVERIFY(defaults.sourceWrap);
    QCOMPARE(defaults.pngScale, app_settings::PngScale::Two);
    QCOMPARE(app_settings::lineSpacingFactor(defaults.lineSpacing), 1.0);
    QCOMPARE(app_settings::pngScaleFactor(defaults.pngScale), 2.0);
    Preferences changed;
    changed.lineSpacing = app_settings::LineSpacing::Relaxed;
    changed.chineseIndent = false;
    changed.sourceTabWidth = app_settings::SourceTabWidth::Four;
    changed.sourceWrap = false;
    changed.pngScale = app_settings::PngScale::Three;
    app_settings::savePreferences(settings, changed);
    QCOMPARE(app_settings::loadPreferences(settings), changed);
    app_settings::savePreferences(settings, Preferences());
    QVERIFY(settings.allKeys().isEmpty());

    SettingsPage page(Preferences{});
    for (const char* name : {"lineSpacingChoice", "pngScaleChoice", "sourceTabWidthChoice"})
      QVERIFY2(page.findChild<QWidget*>(QString::fromLatin1(name)), name);
    auto* indent = page.findChild<ToggleSwitch*>(QStringLiteral("chineseIndentToggle"));
    auto* wrap = page.findChild<ToggleSwitch*>(QStringLiteral("sourceWrapToggle"));
    QVERIFY(indent && wrap);
    QVERIFY(indent->isChecked() && wrap->isChecked());
    indent->click();
    wrap->click();
    QVERIFY(!page.preferences().chineseIndent);
    QVERIFY(!page.preferences().sourceWrap);

    const QString chinese = files_.filePath(QStringLiteral("chinese.md"));
    write(chinese, "\xe4\xb8\xad\xe6\x96\x87\xe6\xae\xb5\xe8\x90\xbd\xe3\x80\x82\n\n"
                   "| a long table row | that runs well past the reading column of the source view, on and on,"
                   " far wider than any window this test opens, so it can only scroll sideways | x |\n");
    MainWindow w;
    w.resize(900, 700);
    w.show();
    w.openPath(chinese);
    waitIdle(w);
    auto* view = w.findChild<DocumentView*>();
    auto bodyFormat = [view] {
      for (QTextBlock block = view->document()->begin(); block.isValid(); block = block.next())
        if (block.text().contains(QChar(0x4e2d))) return block.blockFormat();
      return QTextBlockFormat();
    };
    QCOMPARE(bodyFormat().lineHeight(), 28.0);
    QVERIFY(bodyFormat().textIndent() > 0);
    auto* source = w.findChild<SourceView*>();
    const qreal space = QFontMetricsF(theme::monoFont(14)).horizontalAdvance(QLatin1Char(' '));
    QCOMPARE(source->tabStopDistance(), space * 2);
    QCOMPARE(source->lineWrapMode(), QPlainTextEdit::WidgetWidth);

    w.setPreferences(changed);
    waitIdle(w);
    QCOMPARE(theme::bodyLineHeight(), 32.0);
    QCOMPARE(bodyFormat().lineHeight(), 32.0);
    QCOMPARE(bodyFormat().textIndent(), 0.0);
    QCOMPARE(source->tabStopDistance(), space * 4);
    QCOMPARE(source->lineWrapMode(), QPlainTextEdit::NoWrap);
    w.showSourceMode();
    waitIdle(w);
    QTRY_VERIFY(source->horizontalScrollBar()->maximum() > 0);
    shot(&w, QStringLiteral("source-nowrap"));

    w.setPreferences(Preferences());
    waitIdle(w);
    QCOMPARE(theme::bodyLineHeight(), 28.0);
    QVERIFY(bodyFormat().textIndent() > 0);
    QCOMPARE(source->lineWrapMode(), QPlainTextEdit::WidgetWidth);
    clearStore();
  }

  void releaseAssetsNeedADigestAndAProjectDownload() {
    const QByteArray hash(64, 'a');
    const QString download = QStringLiteral("https://github.com/mirad-tech/vellora/releases/download/v9.0.0/");
    auto asset = [](const QString& name, const QString& url, const QString& digest) {
      QJsonObject object{{QStringLiteral("name"), name}, {QStringLiteral("size"), 10},
                         {QStringLiteral("browser_download_url"), url}};
      if (!digest.isEmpty()) object.insert(QStringLiteral("digest"), digest);
      return object;
    };
    const QString sha = QStringLiteral("sha256:") + QString::fromLatin1(hash);
    const QJsonObject release{
        {QStringLiteral("tag_name"), QStringLiteral("v9.0.0")},
        {QStringLiteral("html_url"), QStringLiteral("https://github.com/mirad-tech/vellora/releases/tag/v9.0.0")},
        {QStringLiteral("assets"),
         QJsonArray{asset(QStringLiteral("Vellora-Setup-9.0.0.exe"), download + QStringLiteral("Vellora-Setup-9.0.0.exe"), sha),
                    // No digest: cannot be verified.
                    asset(QStringLiteral("Vellora-9.0.0-x86_64.AppImage"), download + QStringLiteral("Vellora-9.0.0-x86_64.AppImage"), QString()),
                    // Not the project's release downloads.
                    asset(QStringLiteral("Vellora-9.0.0-aarch64.AppImage"), QStringLiteral("https://example.com/Vellora-9.0.0-aarch64.AppImage"), sha),
                    // Not a SHA-256.
                    asset(QStringLiteral("x.zsync"), download + QStringLiteral("x.zsync"), QStringLiteral("sha256:zz"))}}};
    const QByteArray json = QJsonDocument(release).toJson();
    const auto result = update_check::interpret(json, QStringLiteral("0.2.2"));
    QCOMPARE(result.status, update_check::Result::Status::NewVersion);
    QCOMPARE(result.assets.size(), 1);
    QCOMPARE(result.assets.first().name, QStringLiteral("Vellora-Setup-9.0.0.exe"));
    QCOMPARE(result.assets.first().sha256, hash);
    QVERIFY(!update_check::isProjectDownload(QUrl(QStringLiteral("http://github.com/mirad-tech/vellora/releases/download/v1/x"))));
    QVERIFY(!update_check::isProjectDownload(QUrl(QStringLiteral("https://github.com/mirad-tech/vellora-evil/releases/download/v1/x"))));
    using app_update::Kind;
    QVERIFY(app_update::pickAsset(result.assets, QStringLiteral("9.0.0"), Kind::WindowsInstaller, QString()));
    QVERIFY(!app_update::pickAsset(result.assets, QStringLiteral("9.0.0"), Kind::AppImage, QStringLiteral("x86_64")));
    QVERIFY(!app_update::pickAsset(result.assets, QStringLiteral("9.0.0"), Kind::None, QString()));
    update_check::Asset image{QStringLiteral("Vellora-9.0.0-aarch64.AppImage"), QUrl(), 1, hash};
    QCOMPARE(app_update::pickAsset({image}, QStringLiteral("9.0.0"), Kind::AppImage, QStringLiteral("aarch64"))->name,
             image.name);
    // Windows: each processor type updates with its own Setup, never the other one.
    update_check::Asset setupX64{QStringLiteral("Vellora-Setup-9.0.0.exe"), QUrl(), 1, hash};
    update_check::Asset setupArm{QStringLiteral("Vellora-Setup-9.0.0-arm64.exe"), QUrl(), 1, hash};
    QCOMPARE(app_update::pickAsset({setupArm, setupX64}, QStringLiteral("9.0.0"), Kind::WindowsInstaller,
                                   QStringLiteral("x86_64"))->name, setupX64.name);
    QCOMPARE(app_update::pickAsset({setupX64, setupArm}, QStringLiteral("9.0.0"), Kind::WindowsInstaller,
                                   QStringLiteral("arm64"))->name, setupArm.name);
    QVERIFY(!app_update::pickAsset({setupX64}, QStringLiteral("9.0.0"), Kind::WindowsInstaller, QStringLiteral("arm64")));
    QVERIFY(!app_update::pickAsset({setupArm}, QStringLiteral("9.0.0"), Kind::WindowsInstaller, QStringLiteral("x86_64")));
    QCOMPARE(app_update::updateArch(Kind::WindowsInstaller),
             QSysInfo::buildCpuArchitecture() == QStringLiteral("arm64") ? QStringLiteral("arm64") : QStringLiteral("x86_64"));
    QVERIFY(app_update::updateArch(Kind::None).isEmpty());
  }

  void installableUpdateDownloadsThenRestarts() {
    SettingsPage page(Preferences{});
    page.resize(900, 600);
    page.show();
    page.setCurrentCategory(SettingsPage::Updates);
    auto* button = page.findChild<QPushButton*>(QStringLiteral("openReleaseButton"));
    auto* status = page.findChild<QLabel*>(QStringLiteral("updateStatus"));
    QVERIFY(button && status);
    QSignalSpy action(&page, &SettingsPage::updateActionRequested);
    page.setUpdateInstallable(true);
    page.setUpdateState(SettingsPage::UpdateState::NewVersion, QStringLiteral("9.0.0"),
                        QUrl(QStringLiteral("https://github.com/mirad-tech/vellora/releases/tag/v9.0.0")));
    QCOMPARE(button->text(), ui::tr("下载并安装"));
    QVERIFY(button->isVisible() && button->isEnabled());
    button->click();
    QCOMPARE(action.count(), 1);
    page.setUpdateState(SettingsPage::UpdateState::Downloading, QStringLiteral("42"));
    QVERIFY(!button->isEnabled());
    QVERIFY(status->text().contains(QStringLiteral("42")));
    page.setUpdateState(SettingsPage::UpdateState::ReadyToInstall);
    QCOMPARE(button->text(), ui::tr("重新启动并更新"));
    QVERIFY(button->isEnabled());
    button->click();
    QCOMPARE(action.count(), 2);
    page.setUpdateState(SettingsPage::UpdateState::DownloadFailed, ui::tr("下载失败，请稍后重试。"));
    QCOMPARE(button->text(), ui::tr("下载并安装"));
    QCOMPARE(status->property("error").toBool(), true);
    QVERIFY2(clipped(&page).isEmpty(), qPrintable(clipped(&page).join(QLatin1Char('\n'))));
    // A portable copy only opens the release page: no download is asked for.
    page.setUpdateInstallable(false);
    page.setUpdateState(SettingsPage::UpdateState::NewVersion, QStringLiteral("9.0.0"));
    QCOMPARE(button->text(), ui::tr("查看新版本"));
  }

  void updateCheckTimePersistsAndSurvivesReopeningSettings() {
    clearStore();
    const QString version = QCoreApplication::applicationVersion();
    const QDateTime pastUtc = QDateTime::fromString(QStringLiteral("2024-01-02T09:45:12Z"), Qt::ISODate);
    QVERIFY(pastUtc.isValid());
    const QString pastFormatted = SettingsPage::formatLastChecked(pastUtc);
    const QString expectedPastText = ui::tr("已是最新版本 · 上次检查 %1").arg(pastFormatted);

    // 1. app_settings persistence: round-trip, version invalidation, invalid input, clear.
    {
      QSettings settings;
      app_settings::saveLastUpdateCheck(settings, pastUtc, version);
      QCOMPARE(app_settings::loadLastUpdateCheck(settings, version), pastUtc);
      QVERIFY(!app_settings::loadLastUpdateCheck(settings, QStringLiteral("0.2.1")).isValid());
      // Resetting preferences to defaults must not erase the check timestamp.
      app_settings::savePreferences(settings, Preferences());
      QCOMPARE(app_settings::loadLastUpdateCheck(settings, version), pastUtc);

      settings.setValue(QStringLiteral("updates/lastCheckedAt"), QStringLiteral("not-a-date"));
      QVERIFY(!app_settings::loadLastUpdateCheck(settings, version).isValid());

      app_settings::saveLastUpdateCheck(settings, QDateTime(), version);
      QVERIFY(!settings.contains(QStringLiteral("updates/lastCheckedAt")));
      QVERIFY(!settings.contains(QStringLiteral("updates/lastCheckedVersion")));
    }

    // 2. SettingsPage formatting (today / same year / other year) and explicit detail.
    {
      const QDateTime now(QDate(2026, 6, 15), QTime(14, 30));
      QCOMPARE(SettingsPage::formatLastChecked(QDateTime(QDate(2026, 6, 15), QTime(8, 5)), now),
               QStringLiteral("08:05"));
      QCOMPARE(SettingsPage::formatLastChecked(QDateTime(QDate(2026, 3, 4), QTime(21, 9)), now),
               QStringLiteral("03-04 21:09"));
      QCOMPARE(SettingsPage::formatLastChecked(QDateTime(QDate(2025, 12, 31), QTime(23, 59)), now),
               QStringLiteral("2025-12-31 23:59"));

      SettingsPage page(Preferences{});
      page.setUpdateState(SettingsPage::UpdateState::UpToDate, QStringLiteral("09:45"));
      auto* status = page.findChild<QLabel*>(QStringLiteral("updateStatus"));
      QVERIFY(status);
      QCOMPARE(status->text(), ui::tr("已是最新版本 · 上次检查 %1").arg(QStringLiteral("09:45")));
    }

    auto statusText = [](MainWindow& w) {
      auto* page = w.settingsPage();
      auto* status = page ? page->findChild<QLabel*>(QStringLiteral("updateStatus")) : nullptr;
      return status ? status->text() : QString();
    };
    auto matchesTimestampedStatus = [](const QString& text, const QDateTime& utc, const QDateTime& before,
                                       const QDateTime& after) {
      const QString a = ui::tr("已是最新版本 · 上次检查 %1").arg(SettingsPage::formatLastChecked(utc, before));
      const QString b = ui::tr("已是最新版本 · 上次检查 %1").arg(SettingsPage::formatLastChecked(utc, after));
      return text == a || text == b;
    };

    // 3. Restores historical check timestamp on launch and survives closing/reopening settings.
    {
      QSettings settings;
      app_settings::saveLastUpdateCheck(settings, pastUtc, version);
    }
    {
      MainWindow w;
      w.restoreWorkspace();
      w.openSettings();
      QCOMPARE(statusText(w), expectedPastText);
      w.closeSettings();
      QCoreApplication::processEvents();
      w.openSettings();
      QCOMPARE(statusText(w), expectedPastText);

      // 4. Manual UpToDate updates timestamp, persists, and survives reopen & restart.
      update_check::Result upToDate;
      upToDate.status = update_check::Result::Status::UpToDate;
      upToDate.version = version;
      upToDate.page = update_check::releasesPage();
      const QDateTime before = QDateTime::currentDateTime();
      w.showUpdateResult(upToDate, false);
      const QDateTime after = QDateTime::currentDateTime();

      QDateTime savedUtc;
      {
        QSettings settings;
        savedUtc = app_settings::loadLastUpdateCheck(settings, version);
      }
      QVERIFY(savedUtc.isValid());
      QVERIFY(savedUtc > pastUtc);
      const QString displayedNowText = statusText(w);
      QVERIFY(matchesTimestampedStatus(displayedNowText, savedUtc, before, after));

      w.closeSettings();
      QCoreApplication::processEvents();
      w.openSettings();
      QVERIFY(matchesTimestampedStatus(statusText(w), savedUtc, before, QDateTime::currentDateTime()));

      // 5. Error shows failure on open page without wiping the saved timestamp.
      update_check::Result errorResult;
      errorResult.status = update_check::Result::Status::Error;
      errorResult.error = ui::tr("无法连接到 GitHub，请检查网络后重试。");
      w.showUpdateResult(errorResult, false);
      QCOMPARE(statusText(w), errorResult.error);
      {
        QSettings settings;
        QCOMPARE(app_settings::loadLastUpdateCheck(settings, version), savedUtc);
      }
      w.closeSettings();
      QCoreApplication::processEvents();
      w.openSettings();
      QVERIFY(matchesTimestampedStatus(statusText(w), savedUtc, before, QDateTime::currentDateTime()));
      w.closeSettings();

      MainWindow relaunched;
      relaunched.restoreWorkspace();
      relaunched.openSettings();
      QVERIFY(matchesTimestampedStatus(statusText(relaunched), savedUtc, before, QDateTime::currentDateTime()));
      relaunched.closeSettings();
    }

    // 6. Silent UpToDate refreshes an open settings page and also shows up when opened later.
    clearStore();
    {
      MainWindow w;
      w.restoreWorkspace();
      w.openSettings();
      QCOMPARE(statusText(w), ui::tr("尚未检查"));

      update_check::Result upToDate;
      upToDate.status = update_check::Result::Status::UpToDate;
      upToDate.version = version;
      const QDateTime before = QDateTime::currentDateTime();
      w.showUpdateResult(upToDate, true);
      const QDateTime after = QDateTime::currentDateTime();

      QDateTime savedUtc;
      {
        QSettings settings;
        savedUtc = app_settings::loadLastUpdateCheck(settings, version);
      }
      QVERIFY(savedUtc.isValid());
      QVERIFY(matchesTimestampedStatus(statusText(w), savedUtc, before, after));
      w.closeSettings();
      QCoreApplication::processEvents();
    }
    {
      clearStore();
      MainWindow w;
      w.restoreWorkspace();
      update_check::Result upToDate;
      upToDate.status = update_check::Result::Status::UpToDate;
      upToDate.version = version;
      const QDateTime before = QDateTime::currentDateTime();
      w.showUpdateResult(upToDate, true);
      const QDateTime after = QDateTime::currentDateTime();

      QDateTime savedUtc;
      {
        QSettings settings;
        savedUtc = app_settings::loadLastUpdateCheck(settings, version);
      }
      QVERIFY(savedUtc.isValid());
      w.openSettings();
      QVERIFY(matchesTimestampedStatus(statusText(w), savedUtc, before, qMax(after, QDateTime::currentDateTime())));

      // 7. Finding a new version clears the persisted UpToDate timestamp.
      update_check::Result newer;
      newer.status = update_check::Result::Status::NewVersion;
      newer.version = QStringLiteral("9.0.0");
      newer.page = update_check::releasesPage();
      w.showUpdateResult(newer, false);
      {
        QSettings settings;
        QVERIFY(!settings.contains(QStringLiteral("updates/lastCheckedAt")));
        QVERIFY(!settings.contains(QStringLiteral("updates/lastCheckedVersion")));
      }
      w.closeSettings();

      MainWindow afterNewVersion;
      afterNewVersion.restoreWorkspace();
      afterNewVersion.openSettings();
      QCOMPARE(statusText(afterNewVersion), ui::tr("尚未检查"));
      afterNewVersion.closeSettings();
    }

    // 8. Check record from an older app version resets to Idle after upgrading.
    clearStore();
    {
      QSettings settings;
      app_settings::saveLastUpdateCheck(settings, pastUtc, QStringLiteral("0.1.9"));
    }
    {
      MainWindow upgraded;
      upgraded.restoreWorkspace();
      upgraded.openSettings();
      QCOMPARE(statusText(upgraded), ui::tr("尚未检查"));
      upgraded.closeSettings();
    }

    // 9. Silent NewVersion while Settings > Updates is open updates status without stealing focus.
    clearStore();
    {
      MainWindow w;
      w.restoreWorkspace();
      w.resize(900, 700);
      w.show();
      w.activateWindow();
      QVERIFY(QTest::qWaitForWindowActive(&w));
      w.openSettings();
      SettingsPage* page = w.settingsPage();
      QVERIFY(page);
      page->setCurrentCategory(SettingsPage::Updates);
      auto* startupToggle = page->findChild<QWidget*>(QStringLiteral("startupCheckToggle"));
      auto* releaseButton = page->findChild<QPushButton*>(QStringLiteral("openReleaseButton"));
      QVERIFY(startupToggle && releaseButton);
      startupToggle->setFocus(Qt::OtherFocusReason);
      QCoreApplication::processEvents();
      QCOMPARE(QApplication::focusWidget(), startupToggle);

      update_check::Result newer;
      newer.status = update_check::Result::Status::NewVersion;
      newer.version = QStringLiteral("9.0.0");
      newer.page = update_check::releasesPage();
      w.showUpdateResult(newer, true);
      QCoreApplication::processEvents();
      QCOMPARE(statusText(w), ui::tr("有新版本：%1").arg(QStringLiteral("9.0.0")));
      QVERIFY(releaseButton->isVisible());
      QCOMPARE(QApplication::focusWidget(), startupToggle);

      // Manual check for NewVersion still moves focus to the release button.
      w.showUpdateResult(newer, false);
      QCoreApplication::processEvents();
      QCOMPARE(QApplication::focusWidget(), static_cast<QWidget*>(releaseButton));
      w.closeSettings();
    }
  }

  // -------------------------------------------------------------- what's new
  // Once after an update, a card with the new version's notes (whats_new.h).

  static QString notesVersion() { return whats_new::entries().first().version; }
  static WhatsNewDialog* whatsNewCard(QWidget* host) {
    for (auto* card : host->window()->findChildren<WhatsNewDialog*>())
      if (card->isVisible()) return card;
    return nullptr;
  }
  // Calls `open` (which shows the card and waits for it) and does `act` on
  // the card as soon as it is up. Whatever happens, the card is gone in 5 s.
  static void whileWhatsNewIsUp(QWidget* host, std::function<void(WhatsNewDialog*)> act,
                                const std::function<void()>& open) {
    auto* poll = new QTimer(host);
    poll->setInterval(20);
    connect(poll, &QTimer::timeout, host, [host, poll, act] {
      if (auto* card = whatsNewCard(host)) {
        poll->stop();
        poll->deleteLater();
        act(card);
      }
    });
    poll->start();
    QTimer::singleShot(5000, host, [host] {
      if (auto* card = whatsNewCard(host)) card->close();
    });
    open();
  }


  void whatsNewComesUpOnceAfterAnUpdateOnly() {
    const QString version = notesVersion();
    QVERIFY(whats_new::entryFor(version).isValid());
    QSettings settings;
    // A fresh install: nothing shows, and this version counts as seen.
    QVERIFY(settings.allKeys().isEmpty());
    QVERIFY(!whats_new::checkAtStartup(settings, version));
    QCOMPARE(whats_new::lastSeen(settings), version);
    QVERIFY(!whats_new::checkAtStartup(settings, version));
    // An update from a version that recorded one: it shows, and deciding
    // records nothing (only "不再显示" does).
    whats_new::markSeen(settings, QStringLiteral("0.0.1"));
    QVERIFY(whats_new::checkAtStartup(settings, version));
    QVERIFY(whats_new::checkAtStartup(settings, version));
    QCOMPARE(whats_new::lastSeen(settings), QStringLiteral("0.0.1"));
    // An update from before "what's new": settings, but no version recorded.
    settings.clear();
    settings.setValue(QStringLiteral("window/geometry"), QByteArray("x"));
    QVERIFY(whats_new::checkAtStartup(settings, version));
    // A release without notes, and a downgrade, show nothing.
    whats_new::markSeen(settings, QStringLiteral("0.0.1"));
    QVERIFY(!whats_new::checkAtStartup(settings, QStringLiteral("99.0.0")));
    whats_new::markSeen(settings, QStringLiteral("99.0.0"));
    QVERIFY(!whats_new::checkAtStartup(settings, version));
    QCOMPARE(whats_new::releaseNotesUrl(QStringLiteral("0.5.0")),
             QUrl(QStringLiteral("https://github.com/mirad-tech/vellora/releases/tag/v0.5.0")));
  }

  void whatsNewDontShowAgainRecordsTheVersion() {
    const RunningNotesVersion version;
    {
      QSettings settings;
      whats_new::markSeen(settings, QStringLiteral("0.0.1"));
    }
    MainWindow w;
    w.restoreWorkspace();
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(900, 640), false, 50, true));
    bool shown = false, acted = false;
    whileWhatsNewIsUp(&w, [&acted](WhatsNewDialog* card) {
      acted = true;
      QTest::mouseClick(card->dontShowAgainButton(), Qt::LeftButton);
    }, [&] { shown = w.showWhatsNew(); });
    QVERIFY(shown);
    QVERIFY(acted);
    QTRY_VERIFY(!whatsNewCard(&w));
    QSettings settings;
    QCOMPARE(whats_new::lastSeen(settings), notesVersion());
    QVERIFY(!whats_new::checkAtStartup(settings, notesVersion()));
  }

  void whatsNewClosedAnyOtherWayRecordsNothing() {
    const RunningNotesVersion version;
    {
      QSettings settings;
      whats_new::markSeen(settings, QStringLiteral("0.0.1"));
    }
    MainWindow w;
    w.restoreWorkspace();
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(900, 640), false, 50, true));
    // ×
    bool shown = false;
    whileWhatsNewIsUp(&w, [](WhatsNewDialog* card) { QTest::mouseClick(card->closeButton(), Qt::LeftButton); },
                      [&] { shown = w.showWhatsNew(); });
    QVERIFY(shown);
    QTRY_VERIFY(!whatsNewCard(&w));
    {
      QSettings settings;
      QCOMPARE(whats_new::lastSeen(settings), QStringLiteral("0.0.1"));
      QVERIFY(whats_new::checkAtStartup(settings, notesVersion()));
    }
    // Esc, and a click on the dimming outside the card.
    const whats_new::Entry entry = whats_new::entryFor(notesVersion());
    whats_new::Result result = whats_new::DontShowAgain;
    whileWhatsNewIsUp(&w, [](WhatsNewDialog* card) { QTest::keyClick(card->dontShowAgainButton(), Qt::Key_Escape); },
                      [&] { result = whats_new::show(&w, entry); });
    QCOMPARE(result, whats_new::Closed);
    result = whats_new::DontShowAgain;
    whileWhatsNewIsUp(&w, [](WhatsNewDialog* card) {
      QTest::mouseClick(card->parentWidget(), Qt::LeftButton, Qt::NoModifier, QPoint(4, 4));
    }, [&] { result = whats_new::show(&w, entry); });
    QCOMPARE(result, whats_new::Closed);
    // A click on the card itself (not a button) keeps it open.
    bool stayed = false;
    whileWhatsNewIsUp(&w, [&stayed](WhatsNewDialog* card) {
      QTest::mouseClick(card, Qt::LeftButton, Qt::NoModifier, QPoint(card->width() / 2, card->height() / 2));
      QCoreApplication::processEvents();
      stayed = card->isVisible();
      QTest::mouseClick(card->closeButton(), Qt::LeftButton);
    }, [&] { whats_new::show(&w, entry); });
    QVERIFY(stayed);
    QSettings settings;
    QCOMPARE(whats_new::lastSeen(settings), QStringLiteral("0.0.1"));
  }

  void whatsNewMatchesTheDesignInBothThemes() {
    QVERIFY(ui_language::apply(*qApp, ui_language::Language::Chinese));
    const whats_new::Entry entry = whats_new::entryFor(notesVersion());
    for (const auto mode : {theme::Mode::Light, theme::Mode::Dark}) {
      theme::setMode(mode);
      const bool dark = mode == theme::Mode::Dark;
      MainWindow w;
      VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(900, 640), false, 50, true));
      QStringList problems;
      whileWhatsNewIsUp(&w, [&](WhatsNewDialog* card) {
        QTest::qWait(kSurfaceMotionMs + 150);  // the way in has finished
        if (card->width() != 480) problems << QStringLiteral("width %1").arg(card->width());
        if (card->property("velloraCardRadius").toInt() != theme::radiusDialog()) problems << QStringLiteral("card radius");
        // A quiet eyebrow with the running version; no pill, no icon tiles.
        if (card->findChild<QLabel*>(QStringLiteral("whatsNewEyebrow"))->text() !=
            ui::tr("Vellora %1 更新内容").arg(notesVersion()))
          problems << QStringLiteral("eyebrow");
        if (card->findChild<QLabel*>(QStringLiteral("whatsNewVersion")) ||
            card->findChild<QLabel*>(QStringLiteral("whatsNewIcon")))
          problems << QStringLiteral("pill or icon tiles");
        if (card->findChildren<QWidget*>(QStringLiteral("whatsNewDot")).size() != entry.features.size())
          problems << QStringLiteral("a dot per feature");
        problems << clipped(card);
        const QPixmap shot = w.grab();
        const QImage image = shot.toImage();
        const qreal ratio = shot.devicePixelRatio();
        auto at = [&](QWidget* widget, QPoint p) {
          const QPoint q = widget->mapTo(&w, p);
          return QColor(image.pixel(qRound(q.x() * ratio), qRound(q.y() * ratio)));
        };
        // The card's surface, the dimming beside it and the primary fill.
        const QColor surface = at(card, QPoint(card->width() / 2, card->height() - 4));
        const QColor dimmed = at(card->parentWidget(), QPoint(6, card->parentWidget()->height() / 2));
        auto* primary = card->dontShowAgainButton();
        const QColor fill = at(primary, QPoint(4, primary->height() / 2));
        if (surface != theme::raised())
          problems << QStringLiteral("surface %1, expected %2").arg(surface.name(), theme::raised().name());
        // No header band: the top of the card is the card's surface too.
        const QColor top = at(card, QPoint(card->width() / 2, 6));
        if (top != theme::raised()) problems << QStringLiteral("header band %1").arg(top.name());
        // Each feature's dot is solid, in the text colour.
        auto* dot = card->findChild<QWidget*>(QStringLiteral("whatsNewDot"));
        const QColor dotColor = at(dot, QPoint(4 + 3, dot->height() / 2));
        if (qAbs(dotColor.lightness() - theme::text().lightness()) > 40)
          problems << QStringLiteral("dot %1").arg(dotColor.name());
        if (dark ? fill.lightness() < 200 : fill.lightness() > 40)
          problems << QStringLiteral("primary fill %1").arg(fill.name());
        if (!dark && dimmed.lightness() >= surface.lightness() - 20)
          problems << QStringLiteral("dimming %1 vs card %2").arg(dimmed.name(), surface.name());
        if (dark && surface.lightness() > 60) problems << QStringLiteral("dark surface %1").arg(surface.name());
        test_helpers::saveEnvScreenshot("VELLORA_WHATS_NEW_SHOTS", &w,
                                        dark ? QStringLiteral("whatsnew-dark.png") : QStringLiteral("whatsnew-light.png"));
        QTest::mouseClick(card->closeButton(), Qt::LeftButton);
      }, [&] { whats_new::show(&w, entry); });
      QVERIFY2(problems.isEmpty(), qPrintable((dark ? QStringLiteral("dark: ") : QStringLiteral("light: ")) +
                                              problems.join(QStringLiteral("; "))));
    }
    theme::setMode(theme::Mode::System);
  }

  void whatsNewScrollsInASmallWindow() {
    const whats_new::Entry entry = whats_new::entryFor(notesVersion());
    QWidget host;
    host.resize(420, 300);
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    QStringList problems;
    int scrolledTo = 0;
    whileWhatsNewIsUp(&host, [&](WhatsNewDialog* card) {
      QTest::qWait(kSurfaceMotionMs + 150);  // the way in has finished
      if (!host.rect().contains(QRect(card->mapTo(&host, QPoint(0, 0)), card->size())))
        problems << QStringLiteral("card %1x%2 outside the window").arg(card->width()).arg(card->height());
      auto* bar = card->body()->verticalScrollBar();
      if (bar->maximum() <= 0 || !bar->isVisible()) problems << QStringLiteral("body does not scroll");
      if (!card->dontShowAgainButton()->isVisible() || !card->closeButton()->isVisible())
        problems << QStringLiteral("controls hidden");
      problems << clipped(card);
      QTest::keyClick(card->dontShowAgainButton(), Qt::Key_PageDown);
      scrolledTo = bar->value();
      test_helpers::saveEnvScreenshot("VELLORA_WHATS_NEW_SHOTS", &host, QStringLiteral("whatsnew-small.png"));
      QTest::mouseClick(card->closeButton(), Qt::LeftButton);
    }, [&] { whats_new::show(&host, entry); });
    QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QStringLiteral("; "))));
    QVERIFY(scrolledTo > 0);
  }

  void whatsNewIsTranslatedAndLinksToTheRelease() {
    // init() applies the system's language, English on most CI machines.
    QVERIFY(ui_language::apply(*qApp, ui_language::Language::Chinese));
    const whats_new::Entry chinese = whats_new::entryFor(notesVersion());
    QVERIFY(ui_language::apply(*qApp, ui_language::Language::English));
    const auto restore = qScopeGuard([] {
      ui_language::apply(*qApp, ui_language::Language::Chinese);
      setUrlOpenerForTesting({});
    });
    const whats_new::Entry entry = whats_new::entryFor(notesVersion());
    QVERIFY(entry.title != chinese.title);
    QList<QUrl> opened;
    setUrlOpenerForTesting([&opened](const QUrl& url) { opened << url; return true; });
    QWidget host;
    host.resize(900, 700);
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    QStringList problems;
    whileWhatsNewIsUp(&host, [&](WhatsNewDialog* card) {
      if (card->dontShowAgainButton()->text() != QStringLiteral("Don't show again")) problems << QStringLiteral("primary");
      if (card->releaseNotesButton()->text() != QStringLiteral("View full release notes")) problems << QStringLiteral("link");
      if (card->findChild<QLabel*>(QStringLiteral("whatsNewEyebrow"))->text() !=
          QStringLiteral("What's new in Vellora %1").arg(notesVersion()))
        problems << QStringLiteral("eyebrow");
      if (card->closeButton()->accessibleName() != QStringLiteral("Close")) problems << QStringLiteral("close name");
      static const QRegularExpression han(QStringLiteral("[\\x{3000}-\\x{303f}\\x{4e00}-\\x{9fff}\\x{ff00}-\\x{ffef}]"));
      for (auto* label : card->findChildren<QLabel*>())
        if (han.match(label->text()).hasMatch()) problems << QStringLiteral("Chinese left: ") + label->text();
      problems << clipped(card);
      QTest::qWait(kSurfaceMotionMs + 150);
      test_helpers::saveEnvScreenshot("VELLORA_WHATS_NEW_SHOTS", &host, QStringLiteral("whatsnew-en.png"));
      QTest::mouseClick(card->releaseNotesButton(), Qt::LeftButton);
      if (!card->isVisible()) problems << QStringLiteral("the link closed the card");
      QTest::mouseClick(card->closeButton(), Qt::LeftButton);
    }, [&] { whats_new::show(&host, entry); });
    QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QStringLiteral("; "))));
    QCOMPARE(opened, QList<QUrl>{whats_new::releaseNotesUrl(notesVersion())});
  }

  void aboutOpensWhatsNew() {
    const RunningNotesVersion version;
    MainWindow w;
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(900, 640), false, 50, true));
    w.openSettings();
    SettingsPage* page = w.settingsPage();
    QVERIFY(page);
    page->setCurrentCategory(SettingsPage::About);
    QCoreApplication::processEvents();
    auto* row = page->findChild<QPushButton*>(QStringLiteral("whatsNewRow"));
    QVERIFY(row);
    QVERIFY(row->isVisible());
    QCOMPARE(row->text(), ui::tr("更新内容"));
    bool acted = false;
    whileWhatsNewIsUp(&w, [&acted](WhatsNewDialog* card) {
      acted = true;
      QTest::mouseClick(card->closeButton(), Qt::LeftButton);
    }, [&] { row->click(); });
    QTRY_VERIFY(acted);
    QTRY_VERIFY(!whatsNewCard(&w));
    // A test window never writes the store, whatever was pressed.
    QSettings settings;
    QVERIFY(whats_new::lastSeen(settings).isEmpty());
    QVERIFY(w.settingsPage());
  }

  void whatsNewNeverOffersNotesForALaterRelease() {
    const QString newest = notesVersion();
    // A build older than every entry (0.4.2, or the suite's own 0.2.0) has
    // no notes: never the newer release's.
    QVERIFY(!whats_new::latestUpTo(QStringLiteral("0.4.2")).isValid());
    QVERIFY(!whats_new::latestUpTo(QCoreApplication::applicationVersion()).isValid());
    QVERIFY(!whats_new::latestUpTo(QString()).isValid());
    QVERIFY(!whats_new::latestUpTo(QStringLiteral("nightly")).isValid());
    QCOMPARE(whats_new::latestUpTo(newest).version, newest);
    QCOMPARE(whats_new::latestUpTo(QStringLiteral("99.0.0")).version, newest);
    // So the window opens no card, and About has no row for one.
    MainWindow w;
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(900, 640), false, 50, true));
    bool shown = true, appeared = false;
    whileWhatsNewIsUp(&w, [&appeared](WhatsNewDialog* card) {
      appeared = true;
      QTest::mouseClick(card->closeButton(), Qt::LeftButton);
    }, [&] { shown = w.showWhatsNew(); });
    QVERIFY(!shown);
    QVERIFY(!appeared);
    w.openSettings();
    SettingsPage* page = w.settingsPage();
    QVERIFY(page);
    page->setCurrentCategory(SettingsPage::About);
    QVERIFY(!page->findChild<QPushButton*>(QStringLiteral("whatsNewRow")));
  }

  void whatsNewMatchesVersionsAsTheUpdateCheckDoes() {
    const QString newest = notesVersion();
    QCOMPARE(whats_new::entryFor(QStringLiteral("v") + newest).version, newest);
    QCOMPARE(whats_new::entryFor(newest + QStringLiteral(".0")).version, newest);
    // A pre-release of it is older than the release (update_check), so it
    // has no notes of its own yet; nor has text that is no version.
    const QString preRelease = newest + QStringLiteral("-rc1");
    QCOMPARE(update_check::compareVersions(preRelease, newest), -1);
    QVERIFY(!whats_new::entryFor(preRelease).isValid());
    QVERIFY(whats_new::latestUpTo(preRelease).version != newest);
    QVERIFY(!whats_new::entryFor(QString()).isValid());
    QVERIFY(!whats_new::entryFor(QStringLiteral("nightly")).isValid());
    // The startup check agrees: the pre-release shows nothing, the release does.
    QSettings settings;
    whats_new::markSeen(settings, QStringLiteral("0.0.1"));
    QVERIFY(!whats_new::checkAtStartup(settings, preRelease));
    QVERIFY(whats_new::checkAtStartup(settings, newest));
  }

  void whatsNewOnAPatchReleaseNamesTheNotesOwnVersion() {
    const QString newest = notesVersion();
    QVector<int> parts = update_check::parseVersion(newest);
    while (parts.size() < 3) parts << 0;
    const QString patch = QStringLiteral("%1.%2.%3").arg(parts.at(0)).arg(parts.at(1)).arg(parts.at(2) + 1);
    QCoreApplication::setApplicationVersion(patch);
    const auto restore = qScopeGuard([] {
      QCoreApplication::setApplicationVersion(QStringLiteral("0.2.0"));
      setUrlOpenerForTesting({});
    });
    QVERIFY(!whats_new::entryFor(patch).isValid());
    QCOMPARE(whats_new::latestUpTo(patch).version, newest);
    QList<QUrl> opened;
    setUrlOpenerForTesting([&opened](const QUrl& url) { opened << url; return true; });
    {
      QSettings settings;
      whats_new::markSeen(settings, QStringLiteral("0.0.1"));
    }
    MainWindow w;
    w.restoreWorkspace();
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, guide_, QSize(900, 640), false, 50, true));
    QString eyebrow, tip;
    bool shown = false;
    whileWhatsNewIsUp(&w, [&](WhatsNewDialog* card) {
      eyebrow = card->findChild<QLabel*>(QStringLiteral("whatsNewEyebrow"))->text();
      tip = card->releaseNotesButton()->toolTip();
      QTest::mouseClick(card->releaseNotesButton(), Qt::LeftButton);
      QTest::mouseClick(card->dontShowAgainButton(), Qt::LeftButton);
    }, [&] { shown = w.showWhatsNew(); });
    QVERIFY(shown);
    QTRY_VERIFY(!whatsNewCard(&w));
    // The card names the notes' release and links to its page...
    QCOMPARE(eyebrow, ui::tr("Vellora %1 更新内容").arg(newest));
    QCOMPARE(tip, whats_new::releaseNotesUrl(newest).toString());
    QCOMPARE(opened, QList<QUrl>{whats_new::releaseNotesUrl(newest)});
    // ...while "不再显示" records the version that is running.
    QSettings settings;
    QCOMPARE(whats_new::lastSeen(settings), patch);
  }

  void whatsNewFreshInstallIgnoresFallbackStores() {
    // A key only in a store QSettings falls back on (here the organisation's
    // file; on macOS the system's NSGlobalDomain) is not the app's own.
    QSettings organisation(QSettings::IniFormat, QSettings::UserScope, QCoreApplication::organizationName());
    const auto cleanup = qScopeGuard([&organisation] {
      organisation.clear();
      organisation.sync();
    });
    organisation.setValue(QStringLiteral("AppleLocale"), QStringLiteral("en_US"));
    organisation.sync();
    const QString version = notesVersion();
    {
      QSettings settings;
      QVERIFY(settings.fallbacksEnabled());
      QVERIFY(settings.allKeys().contains(QStringLiteral("AppleLocale")));
      // Still a fresh install: nothing shows, this version counts as seen,
      // and the store's fallbacks are on again afterwards.
      QVERIFY(!whats_new::checkAtStartup(settings, version));
      QCOMPARE(whats_new::lastSeen(settings), version);
      QVERIFY(settings.fallbacksEnabled());
      QVERIFY(settings.allKeys().contains(QStringLiteral("AppleLocale")));
    }
    clearStore();
    {
      // A store whose fallbacks were off keeps them off.
      QSettings settings;
      settings.setFallbacksEnabled(false);
      QVERIFY(!whats_new::checkAtStartup(settings, version));
      QCOMPARE(whats_new::lastSeen(settings), version);
      QVERIFY(!settings.fallbacksEnabled());
    }
  }

  void whatsNewEyebrowStaysClearOfCloseInANarrowWindow() {
    const auto restore = qScopeGuard([] { ui_language::apply(*qApp, ui_language::Language::Chinese); });
    QStringList problems;
    for (const auto language : {ui_language::Language::Chinese, ui_language::Language::English}) {
      QVERIFY(ui_language::apply(*qApp, language));
      const whats_new::Entry entry = whats_new::entryFor(notesVersion());
      for (const int width : {240, 300, 900}) {
        QWidget host;
        host.resize(width, 480);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        whileWhatsNewIsUp(&host, [&](WhatsNewDialog* card) {
          QTest::qWait(kSurfaceMotionMs + 150);  // the way in has finished
          auto* eyebrow = card->findChild<QLabel*>(QStringLiteral("whatsNewEyebrow"));
          auto* close = card->closeButton();
          const QRect text(eyebrow->mapTo(card, QPoint(0, 0)), eyebrow->size());
          const QRect cross(close->mapTo(card, QPoint(0, 0)), close->size());
          // The eyebrow's lines are laid out in its own width: it ends left of ×.
          if (text.right() >= cross.left())
            problems << QStringLiteral("%1 px: eyebrow ends at %2, × starts at %3")
                            .arg(width).arg(text.right()).arg(cross.left());
          // And is tall enough for the lines it wraps into at that width.
          if (eyebrow->height() < eyebrow->heightForWidth(eyebrow->width()))
            problems << QStringLiteral("%1 px: eyebrow clipped").arg(width);
          QTest::mouseClick(close, Qt::LeftButton);
        }, [&] { whats_new::show(&host, entry); });
      }
    }
    QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QStringLiteral("; "))));
  }

  // The 12 px "还有这些" line is set in points at the card's own DPI (its
  // window's screen), not at the parentless body's fallback, and is set
  // again when the window moves to another screen.
  void whatsNewSmallLineFollowsTheWindowsScreen() {
    QWidget host;
    host.resize(900, 640);
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    QStringList problems;
    whileWhatsNewIsUp(&host, [&](WhatsNewDialog* card) {
      auto* more = card->findChild<QLabel*>(QStringLiteral("whatsNewMore"));
      if (!more) {
        problems << QStringLiteral("no whatsNewMore line");
      } else {
        const qreal expected = 12.0 * 72.0 / card->logicalDpiY();
        if (!qFuzzyCompare(more->font().pointSizeF(), expected))
          problems << QStringLiteral("line at %1 pt, card DPI wants %2 pt").arg(more->font().pointSizeF()).arg(expected);
        // Moved to another screen: the line is set again for it.
        QFont wrong = more->font();
        wrong.setPointSizeF(30);
        more->setFont(wrong);
        if (QWindow* handle = host.windowHandle()) {
          emit handle->screenChanged(handle->screen());
          if (!qFuzzyCompare(more->font().pointSizeF(), expected))
            problems << QStringLiteral("after a screen change the line is %1 pt").arg(more->font().pointSizeF());
          if (more->height() < more->heightForWidth(more->width()))
            problems << QStringLiteral("line clipped after a screen change");
        } else {
          problems << QStringLiteral("host has no window handle");
        }
      }
      QTest::mouseClick(card->closeButton(), Qt::LeftButton);
    }, [&] {
      // Release notes may leave out the small line; give the card one so it is checked.
      whats_new::Entry entry = whats_new::entryFor(notesVersion());
      if (entry.more.isEmpty()) entry.more = QStringLiteral("Also: a small closing line.");
      whats_new::show(&host, entry);
    });
    QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QStringLiteral("; "))));
  }

  void whatsNewRowIconFollowsTheTheme() {
    const RunningNotesVersion version;
    const QString chevron = QStringLiteral("<path d='M8 6l4 4-4 4'/>");
    auto image = [](const QIcon& icon) { return icon.pixmap(QSize(14, 14)).toImage(); };
    MainWindow w;
    w.resize(1000, 700);
    w.show();
    Preferences light;
    light.theme = ThemeChoice::Light;
    w.setPreferences(light);
    QCoreApplication::processEvents();
    w.openSettings();
    QVERIFY(w.settingsPage());
    auto* row = w.settingsPage()->findChild<QPushButton*>(QStringLiteral("whatsNewRow"));
    QVERIFY(row);
    const QImage lightIcon = image(row->icon());
    QCOMPARE(lightIcon, image(chromeStrokeIcon(chevron)));
    Preferences dark;
    dark.theme = ThemeChoice::Dark;
    w.setPreferences(dark);
    QCoreApplication::processEvents();
    QVERIFY(theme::isDark());
    QVERIFY(w.settingsPage());
    row = w.settingsPage()->findChild<QPushButton*>(QStringLiteral("whatsNewRow"));
    QVERIFY(row);
    // Redrawn in the dark theme's colour, like the page's other icons.
    QCOMPARE(image(row->icon()), image(chromeStrokeIcon(chevron)));
    QVERIFY(image(row->icon()) != lightIcon);
    theme::setMode(theme::Mode::System);
  }

  // The offscreen platform has a single screen, so the placement rules are
  // checked on made-up layouts. Seen on Windows, Qt 6.12.1: no saved geometry,
  // the cursor on a 150% monitor beside a 100% one, and Qt's own placement
  // put the window at (-1281, -31), off every screen.
  void windowPlacementKeepsTheTitleBarOnAScreen() {
    using namespace window_placement;
    const QRect scaled(0, 0, 1707, 1019);       // 2560x1600 at 150%, taskbar off
    const QRect plain(1707, 0, 2560, 1400);     // 2560x1440 at 100%
    const QList<QRect> screens{scaled, plain};
    auto inside = [](const QRect& rect, const QRect& screen) {
      return screen.adjusted(kMargin, kMargin + kTitleBar, -kMargin, -kMargin).contains(rect);
    };

    // A first launch: 820x900 centred on the cursor's screen, shrunk on a small one.
    const QRect first = centered(QSize(820, 900), plain);
    QCOMPARE(first.size(), QSize(820, 900));
    QVERIFY(inside(first, plain));
    QVERIFY(qAbs(first.center().x() - plain.center().x()) <= 1);
    const QRect small(0, 0, 1280, 680);
    const QRect fitted = centered(QSize(820, 900), small);
    QCOMPARE(fitted.width(), 820);
    QCOMPARE(fitted.height(), 680 - 2 * kMargin - kTitleBar);
    QVERIFY(inside(fitted, small));
    QVERIFY(titleBarVisible(fitted, {small}));

    // Restored where it was: on screen, or only partly (the title bar shows), left alone.
    const QRect onScreen(300, 120, 820, 900);
    QCOMPARE(keepVisible(onScreen, screens, QPoint(10, 10)), onScreen);
    const QRect hangingOff(1500, 400, 820, 900);  // across both screens and the bottom edge
    QCOMPARE(keepVisible(hangingOff, screens, QPoint(10, 10)), hangingOff);

    // The reported position: brought onto the cursor's screen, centred there.
    const QRect lost(-1273, 0, 820, 900);
    QVERIFY(!titleBarVisible(lost, screens));
    const QRect back = keepVisible(lost, screens, plain.center());
    QCOMPARE(back.size(), lost.size());
    QVERIFY(inside(back, plain));
    QVERIFY(titleBarVisible(back, screens));
    // With the cursor on no screen, the nearest screen takes it.
    QVERIFY(inside(keepVisible(lost, screens, QPoint(-5000, -5000)), scaled));
    const QRect farRight(9000, 200, 820, 900);
    QVERIFY(inside(keepVisible(farRight, screens, QPoint(-5000, -5000)), plain));

    // Title bar above the top edge: moved down just enough, x kept.
    const QRect tooHigh(400, 5, 820, 900);
    QVERIFY(!titleBarVisible(tooHigh, screens));
    const QRect lowered = keepVisible(tooHigh, screens, QPoint(10, 10));
    QCOMPARE(lowered.left(), 400);
    QCOMPARE(lowered.top(), kMargin + kTitleBar);
    QVERIFY(titleBarVisible(lowered, screens));

    // A window from a bigger monitor that is gone: shrunk to fit the one left.
    const QRect huge(-3000, -200, 2400, 1500);
    const QRect shrunk = keepVisible(huge, {scaled}, QPoint(10, 10));
    QVERIFY(inside(shrunk, scaled));
    QVERIFY(titleBarVisible(shrunk, {scaled}));
    // No screens at all (nothing to measure against): left as it is.
    QCOMPARE(keepVisible(lost, {}, QPoint()), lost);
  }

  void settingRowDoesNotOscillateAcrossStackThreshold() {
    SettingsPage page(Preferences{});
    page.resize(500, 640);
    page.show();
    page.setCurrentCategory(SettingsPage::Editing);
    QCoreApplication::processEvents();
    auto* select = page.findChild<SelectBox*>(QStringLiteral("autoSaveChoice"));
    QVERIFY(select);
    QWidget* row = select->parentWidget();
    QVERIFY(row && row->property("cardRow").toBool());
    auto* box = qobject_cast<QBoxLayout*>(row->layout());
    QVERIFY(box);

    // Sweep every single pixel around the stacking boundary: the row must cross
    // from TopToBottom to LeftToRight once and stay steady at every width.
    const QMargins m = box->contentsMargins();
    const int controlWidth = qMax(select->sizeHint().width(), select->minimumWidth());
    const int threshold = controlWidth + 16 + 160 + m.left() + m.right();
    const int overhead = page.width() - row->width();
    for (int targetWidth = threshold - 12; targetWidth <= threshold + 12; ++targetWidth) {
      page.resize(targetWidth + overhead, 640);
      QCoreApplication::processEvents();
      QTest::qWait(5);
      const int actualWidth = row->width();
      const auto first = box->direction();
      QCOMPARE(first, actualWidth < threshold ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
      // Settling another event-loop pass at the same width never flips direction.
      QCoreApplication::processEvents();
      QCOMPARE(box->direction(), first);
    }
  }

  void selectPopupMouseOpenAndLeaveClearHighlight() {
    MainWindow w;
    w.resize(900, 640);
    w.show();
    Preferences light;
    light.theme = ThemeChoice::Light;
    w.setPreferences(light);
    w.openSettings();
    SettingsPage* page = w.settingsPage();
    QVERIFY(page);
    page->setCurrentCategory(SettingsPage::Editing);
    auto* select = page->findChild<SelectBox*>(QStringLiteral("autoSaveChoice"));
    QVERIFY(select);
    QTest::mouseClick(select, Qt::LeftButton);
    QTRY_VERIFY(select->isOpen());
    QWidget* menu = select->popup();
    QVERIFY(menu);
    QTest::qWait(300);

    constexpr int kPad = 4, kRow = 32;
    const int sampleX = menu->width() - 28;
    const auto rowColor = [&](int row) {
      QImage image(menu->size(), QImage::Format_ARGB32_Premultiplied);
      image.fill(Qt::transparent);
      menu->render(&image);
      return image.pixelColor(sampleX, kPad + row * (kRow + 1) + kRow / 2);
    };
    const auto same = [](const QColor& a, const QColor& b) {
      return qAbs(a.red() - b.red()) + qAbs(a.green() - b.green()) + qAbs(a.blue() - b.blue()) <= 3;
    };

    // Opened by mouse click: no row is painted highlighted yet.
    const int otherRow = select->current() == 0 ? 1 : 0;
    const QColor card = rowColor(otherRow);
    QVERIFY(same(rowColor(select->current()), card));

    // Moving onto row 2 highlights only row 2.
    const QPoint onRow2(sampleX, kPad + 2 * (kRow + 1) + kRow / 2);
    QTest::mouseMove(menu, onRow2);
    QCoreApplication::processEvents();
    const QColor lit = rowColor(2);
    QVERIFY(!same(lit, card));
    QVERIFY(same(rowColor(0), card));

    // Moving into the 4 px padding or leaving the popup clears the highlight.
    QTest::mouseMove(menu, QPoint(sampleX, 1));
    QCoreApplication::processEvents();
    QVERIFY(same(rowColor(2), card));
    QTest::mouseMove(menu, onRow2);
    QCoreApplication::processEvents();
    QVERIFY(!same(rowColor(2), card));
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(menu, &leave);
    QCoreApplication::processEvents();
    QVERIFY(same(rowColor(2), card));

    // Pressing in the outer padding and releasing on a row does not pick it.
    const int before = select->current();
    QTest::mousePress(menu, Qt::LeftButton, Qt::NoModifier, QPoint(sampleX, 1));
    QTest::mouseRelease(menu, Qt::LeftButton, Qt::NoModifier, onRow2);
    QCoreApplication::processEvents();
    QVERIFY(select->isOpen());
    QCOMPARE(select->current(), before);
    QTest::keyClick(menu, Qt::Key_Escape);
    QTRY_VERIFY(!select->isOpen());
    theme::setMode(theme::Mode::System);
  }

  void shortcutChangesSyncEditingHintsTooltipsAndConflicts() {
    const auto restore = qScopeGuard([] { shortcuts::setOverrides({}); });
    MainWindow w;
    w.resize(1000, 700);
    w.show();
    Preferences prefs;
    prefs.autoSave = app_settings::AutoSave::Off;
    w.setPreferences(prefs);
    w.openSettings();
    SettingsPage* page = w.settingsPage();
    QVERIFY(page);
    page->setCurrentCategory(SettingsPage::Shortcuts);

    auto findKeyButton = [&](shortcuts::Action action) -> QAbstractButton* {
      const QString name = ui::tr("%1 的快捷键").arg(shortcuts::name(action));
      for (QAbstractButton* btn : page->findChildren<QAbstractButton*>())
        if (btn->accessibleName() == name) return btn;
      return nullptr;
    };
    auto findEditingHint = [&](const QString& needle) -> QLabel* {
      for (QLabel* label : page->findChildren<QLabel*>())
        if (label->property("hint").toBool() && label->text().contains(needle)) return label;
      return nullptr;
    };

    // Rebinding Save immediately updates the Editing page's manual-save description.
    QAbstractButton* saveBtn = findKeyButton(shortcuts::Action::Save);
    QVERIFY(saveBtn);
    saveBtn->click();
    QVERIFY(shortcuts::recording());
    QTest::keyClick(saveBtn, Qt::Key_S, Qt::ControlModifier | Qt::AltModifier);
    QVERIFY(!shortcuts::recording());
    QVERIFY2(findEditingHint(QStringLiteral("Ctrl+Alt+S")), "Editing hint lagged behind Save shortcut change");

    // Multi-binding shortcut (Strike): rebinding to a single key clears the old multi-key tooltip.
    QAbstractButton* strikeBtn = findKeyButton(shortcuts::Action::Strike);
    QVERIFY(strikeBtn);
    QVERIFY2(strikeBtn->toolTip().contains(QStringLiteral("Ctrl+Shift+S")), qPrintable(strikeBtn->toolTip()));
    strikeBtn->click();
    QTest::keyClick(strikeBtn, Qt::Key_X, Qt::ControlModifier | Qt::AltModifier);
    QCOMPARE(strikeBtn->toolTip(), QString());

    // Conflict banner on another row is cleared by "全部恢复默认", and hidden
    // while recording releases the keyboard grab & global recording flag.
    QAbstractButton* boldBtn = findKeyButton(shortcuts::Action::Bold);
    QAbstractButton* italicBtn = findKeyButton(shortcuts::Action::Italic);
    QVERIFY(boldBtn && italicBtn);
    boldBtn->click();
    QTest::keyClick(boldBtn, Qt::Key_K, Qt::ControlModifier | Qt::AltModifier);
    italicBtn->click();
    QTest::keyClick(italicBtn, Qt::Key_K, Qt::ControlModifier | Qt::AltModifier);
    auto* conflictLabel = italicBtn->parentWidget()->findChild<QLabel*>(QStringLiteral("shortcutConflict"));
    QVERIFY(conflictLabel && conflictLabel->isVisible());
    auto* resetAll = page->findChild<QPushButton*>(QStringLiteral("resetShortcutsButton"));
    QVERIFY(resetAll && resetAll->isEnabled());
    resetAll->click();
    QVERIFY(!conflictLabel->isVisible());
    QVERIFY(findEditingHint(QStringLiteral("Ctrl+S")));

    // Hiding a recording KeyCapsButton releases shortcuts::recording().
    saveBtn->click();
    QVERIFY(shortcuts::recording());
    page->setCurrentCategory(SettingsPage::Editing);
    QVERIFY(!shortcuts::recording());
  }

  // Recording an action's first default key again restores all of its default
  // keys (Strike has two), unless another action took one of them meanwhile.
  void rerecordingPrimaryDefaultKeepsSecondDefault() {
    const auto restore = qScopeGuard([] { shortcuts::setOverrides({}); });
    MainWindow w;
    w.resize(1000, 700);
    w.show();
    w.setPreferences(Preferences{});
    w.openSettings();
    SettingsPage* page = w.settingsPage();
    QVERIFY(page);
    page->setCurrentCategory(SettingsPage::Shortcuts);
    auto findKeyButton = [&](shortcuts::Action action) -> QAbstractButton* {
      const QString name = ui::tr("%1 的快捷键").arg(shortcuts::name(action));
      for (QAbstractButton* btn : page->findChildren<QAbstractButton*>())
        if (btn->accessibleName() == name) return btn;
      return nullptr;
    };
    const QString strike = shortcuts::id(shortcuts::Action::Strike);
    QCOMPARE(shortcuts::defaults(shortcuts::Action::Strike).size(), 2);
    QAbstractButton* strikeBtn = findKeyButton(shortcuts::Action::Strike);
    QAbstractButton* boldBtn = findKeyButton(shortcuts::Action::Bold);
    QVERIFY(strikeBtn && boldBtn);

    // The default first key recorded as is: nothing is stored, both keys stay.
    strikeBtn->click();
    QTest::keyClick(strikeBtn, Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
    QVERIFY(!page->preferences().shortcuts.contains(strike));
    QCOMPARE(shortcuts::bindings(shortcuts::Action::Strike, page->preferences().shortcuts),
             shortcuts::defaults(shortcuts::Action::Strike));

    // Changed, then back to the first default: the second default returns too.
    strikeBtn->click();
    QTest::keyClick(strikeBtn, Qt::Key_X, Qt::ControlModifier | Qt::AltModifier);
    QCOMPARE(page->preferences().shortcuts.value(strike), QStringLiteral("Ctrl+Alt+X"));
    strikeBtn->click();
    QTest::keyClick(strikeBtn, Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
    QVERIFY(!page->preferences().shortcuts.contains(strike));
    QVERIFY(strikeBtn->toolTip().contains(QStringLiteral("Ctrl+Shift+S")));

    // Bold took the second default meanwhile: Strike keeps only its first key.
    strikeBtn->click();
    QTest::keyClick(strikeBtn, Qt::Key_X, Qt::ControlModifier | Qt::AltModifier);
    boldBtn->click();
    QTest::keyClick(boldBtn, Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(page->preferences().shortcuts.value(shortcuts::id(shortcuts::Action::Bold)),
             QStringLiteral("Ctrl+Shift+S"));
    strikeBtn->click();
    QTest::keyClick(strikeBtn, Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(page->preferences().shortcuts.value(strike), QStringLiteral("Ctrl+Shift+X"));
  }

  // The downloaded update is checked again right before it runs, and a Setup
  // waits under a fresh name that the next launch cleans up.
  void updateFileIsVerifiedBeforeInstallAndCleanedUp() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    // The temp folder comes from TMPDIR on Unix and from TMP/TEMP on Windows.
    const QList<QByteArray> tempVariables = {"TMPDIR", "TMP", "TEMP"};
    QList<QPair<QByteArray, QByteArray>> oldTemp;
    for (const QByteArray& name : tempVariables) oldTemp.append({name, qgetenv(name.constData())});
    const auto restoreTmp = qScopeGuard([oldTemp] {
      for (const auto& [name, value] : oldTemp) {
        if (value.isEmpty()) qunsetenv(name.constData());
        else qputenv(name.constData(), value);
      }
    });
    for (const QByteArray& name : tempVariables) qputenv(name.constData(), QFile::encodeName(QDir::toNativeSeparators(temp.path())));
    QCOMPARE(QFileInfo(QDir::tempPath()).canonicalFilePath(), QFileInfo(temp.path()).canonicalFilePath());
    update_check::Asset asset;
    asset.name = QStringLiteral("Vellora-Setup-9.0.0.exe");
    const QString first = app_update::downloadPath(app_update::Kind::WindowsInstaller, asset);
    const QString second = app_update::downloadPath(app_update::Kind::WindowsInstaller, asset);
    QVERIFY(first != second);
    QVERIFY(first.endsWith(asset.name));
    QCOMPARE(QFileInfo(first).absolutePath(), QFileInfo(temp.path()).absoluteFilePath());

    const QByteArray payload("setup bytes");
    auto writeFile = [](const QString& path, const QByteArray& bytes) {
      QFile file(path);
      return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
    };
    QVERIFY(writeFile(first, payload));
    const QByteArray sha = QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex();
    QVERIFY(app_update::fileMatches(first, sha));
    QVERIFY(!app_update::fileMatches(first, QByteArray(64, 'a')));
    // Matching: goes on to the install step (none for this kind).
    QCOMPARE(app_update::install(app_update::Kind::None, first, sha), ui::tr("这个版本无法在应用内更新。"));
    QVERIFY(QFileInfo::exists(first));
    // Changed since the download: refused and deleted, never run.
    QVERIFY(writeFile(first, QByteArray("tampered")));
    QCOMPARE(app_update::install(app_update::Kind::WindowsInstaller, first, sha),
             ui::tr("下载的文件校验不一致，已删除。"));
    QVERIFY(!QFileInfo::exists(first));
    QVERIFY(!app_update::install(app_update::Kind::WindowsInstaller, second, QByteArray()).isEmpty());
    // Missing expected checksum: refused without deleting an intact file.
    QVERIFY(writeFile(second, payload));
    QCOMPARE(app_update::install(app_update::Kind::WindowsInstaller, second, QByteArray()),
             ui::tr("这个版本没有可校验的安装文件。"));
    QVERIFY(QFileInfo::exists(second));

    // Leftovers of earlier updates go; unrelated files stay.
    QVERIFY(writeFile(second + QStringLiteral(".part"), payload));
    const QString unrelated = QDir(temp.path()).filePath(QStringLiteral("Vellora-Setup-9.0.0.exe"));
    QVERIFY(writeFile(unrelated, payload));
    app_update::removeLeftovers(app_update::Kind::None);
    QVERIFY(!QFileInfo::exists(second));
    QVERIFY(!QFileInfo::exists(second + QStringLiteral(".part")));
    QVERIFY(QFileInfo::exists(unrelated));
  }

  void outlineJumpWorksBothWaysWithAutoHideToolbar() {
    qApp->setProperty("velloraTestSurfaceMotion", true);
    const auto restoreMotion = qScopeGuard([] { qApp->setProperty("velloraTestSurfaceMotion", QVariant()); });
    QString markdown = QStringLiteral("# Top\n\n");
    for (int i = 0; i < 40; ++i)
      markdown += QStringLiteral("Paragraph %1 with enough text to keep the document scrollable.\n\n").arg(i);
    markdown += QStringLiteral("# Middle\n\n");
    for (int i = 40; i < 80; ++i)
      markdown += QStringLiteral("Paragraph %1 with enough text to keep the document scrollable.\n\n").arg(i);
    markdown += QStringLiteral("# Bottom\n\nClosing line.\n");
    const QString path = files_.filePath(QStringLiteral("outline-autohide.md"));
    write(path, markdown.toUtf8());

    MainWindow w;
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, path, QSize(1200, 760), false, 50, true));
    auto* view = w.findChild<DocumentView*>();
    auto* toolbar = w.findChild<Toolbar*>();
    auto* side = w.findChild<SidePanel*>();
    auto* strip = w.findChild<TabStrip*>();
    QVERIFY(view && toolbar && side);
    Preferences prefs;
    prefs.autoHideToolbar = true;
    w.setPreferences(prefs);
    auto waitToolbarMotion = [&] { test_helpers::waitForMotion(w, QStringLiteral("toolbarMotion")); };
    auto waitSidebarMotion = [&] { test_helpers::waitForMotion(w, QStringLiteral("sidebarMotion")); };
    // Warm up the outline buttons, then close and reopen so the jump fires
    // while sidebarMotion is actively running.
    if (side->isHidden()) w.toggleSidebar();
    side->setCurrentTab(SidePanel::Outline);
    QTRY_VERIFY_WITH_TIMEOUT(side->outline()->findChildren<QPushButton*>().size() == 3, 5000);
    waitSidebarMotion();
    w.toggleSidebar();
    waitSidebarMotion();
    QScrollBar* bar = view->verticalScrollBar();
    QVERIFY(bar->maximum() > 4 * toolbar->height());
    pointAtDocument(w);
    auto headingWindowRect = [&](const QString& text) -> QRect {
      for (QTextBlock block = view->document()->begin(); block.isValid(); block = block.next()) {
        if (block.text().trimmed() != text) continue;
        const QRectF docRect = view->document()->documentLayout()->blockBoundingRect(block);
        const int topPx = qRound(docRect.top() + 32 - bar->value());
        const int bottomPx = qRound(docRect.bottom() + 32 - bar->value());
        const QPoint topPt = view->viewport()->mapTo(&w, QPoint(0, topPx));
        const QPoint bottomPt = view->viewport()->mapTo(&w, QPoint(0, bottomPx));
        return QRect(topPt.x(), topPt.y(), qMax(1, qRound(docRect.width())), qMax(1, bottomPt.y() - topPt.y()));
      }
      return {};
    };
    auto topChromeBottom = [&]() -> int {
      int edge = 0;
      if (toolbar->isVisibleTo(&w))
        edge = qMax(edge, toolbar->mapTo(&w, QPoint(0, toolbar->height())).y());
      if (strip && strip->isVisibleTo(&w))
        edge = qMax(edge, strip->mapTo(&w, QPoint(0, strip->height())).y());
      return edge;
    };
    auto verifyHeadingVisible = [&](const QString& text, bool expectFloatingMargin) {
      const QRect rect = headingWindowRect(text);
      const int chromeEdge = topChromeBottom();
      const int viewBottom = view->viewport()->mapTo(&w, QPoint(0, view->viewport()->height())).y();
      QVERIFY2(!rect.isEmpty(), qPrintable(text));
      QVERIFY2(rect.top() >= chromeEdge,
               qPrintable(QStringLiteral("%1 top=%2 chromeEdge=%3").arg(text).arg(rect.top()).arg(chromeEdge)));
      QVERIFY2(rect.bottom() <= viewBottom,
               qPrintable(QStringLiteral("%1 bottom=%2 viewBottom=%3").arg(text).arg(rect.bottom()).arg(viewBottom)));
      if (expectFloatingMargin) {
        QVERIFY2(rect.top() - chromeEdge <= 40,
                 qPrintable(QStringLiteral("%1 gap=%2").arg(text).arg(rect.top() - chromeEdge)));
      }
    };

    QVector<int> seen;
    connect(bar, &QScrollBar::valueChanged, &w, [&seen](int value) { seen.append(value); });

    // Jump down while the docked sidebar expand animation is actively running:
    // sidebar layout passes must not stop headingScrollAnimation, and there
    // must be no initial jump to target and back.
    const int initialMax = bar->maximum();
    w.toggleSidebar();
    const QPointer<QVariantAnimation> sideAnim = w.findChild<QVariantAnimation*>(QStringLiteral("sidebarMotion"));
    QVERIFY(sideAnim && sideAnim->state() == QAbstractAnimation::Running);
    QVERIFY(side->isVisible() && !side->isFloating());
    QList<QPushButton*> buttons = side->outline()->findChildren<QPushButton*>();
    QCOMPARE(buttons.size(), 3);
    buttons.last()->click();
    const QPointer<QVariantAnimation> anim = view->findChild<QVariantAnimation*>(QStringLiteral("headingScrollAnimation"));
    QVERIFY(anim && anim->state() == QAbstractAnimation::Running);
    QVERIFY(bar->value() < initialMax / 2);
    for (int value : seen) QVERIFY2(value < initialMax - 4, qPrintable(QString::number(value)));
    QTRY_VERIFY_WITH_TIMEOUT(!anim || anim->state() == QAbstractAnimation::Stopped, 2500);
    QTRY_VERIFY_WITH_TIMEOUT(!sideAnim || sideAnim->state() == QAbstractAnimation::Stopped, 2500);
    waitSidebarMotion();
    waitToolbarMotion();
    QVERIFY(w.toolbarHidden());
    QVERIFY2(bar->value() > bar->maximum() - 120, qPrintable(QString::number(bar->value())));
    verifyHeadingVisible(QStringLiteral("Bottom"), false);

    // After sidebar motion settles: jump up to Middle and verify the revealed
    // floating toolbar (and tab strip, if visible) does not cover the heading.
    buttons = side->outline()->findChildren<QPushButton*>();
    buttons.at(1)->click();
    QVERIFY(anim && anim->state() == QAbstractAnimation::Running);
    QTRY_VERIFY_WITH_TIMEOUT(!anim || anim->state() == QAbstractAnimation::Stopped, 2500);
    waitToolbarMotion();
    QVERIFY(!w.toolbarHidden());
    QVERIFY(toolbar->isVisibleTo(&w));
    verifyHeadingVisible(QStringLiteral("Middle"), true);

    // Jump down again to Bottom, then back up to Top (toolbar docks back).
    buttons.last()->click();
    QVERIFY(anim && anim->state() == QAbstractAnimation::Running);
    QTRY_VERIFY_WITH_TIMEOUT(!anim || anim->state() == QAbstractAnimation::Stopped, 2500);
    waitToolbarMotion();
    QVERIFY(w.toolbarHidden());
    verifyHeadingVisible(QStringLiteral("Bottom"), false);

    buttons.first()->click();
    QVERIFY(anim && anim->state() == QAbstractAnimation::Running);
    QTRY_VERIFY_WITH_TIMEOUT(!anim || anim->state() == QAbstractAnimation::Stopped, 2500);
    waitToolbarMotion();
    QVERIFY(!w.toolbarHidden());
    QVERIFY2(bar->value() <= 40, qPrintable(QString::number(bar->value())));
    QVERIFY(view->viewport()->mapTo(&w, QPoint(0, 0)).y() >= toolbar->mapTo(&w, QPoint(0, toolbar->height())).y());
    verifyHeadingVisible(QStringLiteral("Top"), false);

    // Redirect mid-flight toward Middle, then verify explicit interruption stops the scroll.
    buttons.last()->click();
    QVERIFY(anim && anim->state() == QAbstractAnimation::Running);
    QTest::qWait(30);
    buttons.at(1)->click();
    QVERIFY(anim && anim->state() == QAbstractAnimation::Running);
    QTRY_VERIFY_WITH_TIMEOUT(!anim || anim->state() == QAbstractAnimation::Stopped, 2500);
    waitToolbarMotion();
    QVERIFY2(bar->value() > 200 && bar->value() < bar->maximum() - 200, qPrintable(QString::number(bar->value())));
    verifyHeadingVisible(QStringLiteral("Middle"), true);

    buttons.first()->click();
    QVERIFY(anim && anim->state() == QAbstractAnimation::Running);
    QTest::qWait(20);
    const int interrupted = qMax(100, bar->value());
    view->setScrollValue(interrupted);
    QVERIFY(anim && anim->state() == QAbstractAnimation::Stopped);
    QTest::qWait(100);
    QCOMPARE(bar->value(), interrupted);
  }

  void outlineJumpReflowsDuringNarrowSidebarMotion() {
    qApp->setProperty("velloraTestSurfaceMotion", true);
    const auto restoreMotion = qScopeGuard([] { qApp->setProperty("velloraTestSurfaceMotion", QVariant()); });
    QString markdown = QStringLiteral("# Top\n\n");
    for (int i = 0; i < 36; ++i)
      markdown += QStringLiteral(
                      "Paragraph %1 with long wrapping text so narrowing the reading column reflows the document "
                      "height during sidebar expansion.\n\n")
                      .arg(i);
    markdown += QStringLiteral("# Middle\n\n");
    for (int i = 36; i < 72; ++i)
      markdown += QStringLiteral(
                      "Paragraph %1 with long wrapping text so narrowing the reading column reflows the document "
                      "height during sidebar expansion.\n\n")
                      .arg(i);
    markdown += QStringLiteral("# Bottom\n\nClosing line.\n");
    const QString path = files_.filePath(QStringLiteral("outline-reflow.md"));
    write(path, markdown.toUtf8());

    // Just wide enough to keep the sidebar docked (>= 1024px) while expanding
    // the 232px sidebar narrows the reading column below the 800px cap.
    MainWindow w;
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, path, QSize(1028, 760), false, 50, true));
    auto* view = w.findChild<DocumentView*>();
    auto* toolbar = w.findChild<Toolbar*>();
    auto* side = w.findChild<SidePanel*>();
    auto* strip = w.findChild<TabStrip*>();
    QVERIFY(view && toolbar && side);
    Preferences prefs;
    prefs.autoHideToolbar = true;
    w.setPreferences(prefs);
    auto waitToolbarMotion = [&] { test_helpers::waitForMotion(w, QStringLiteral("toolbarMotion")); };
    auto waitSidebarMotion = [&] { test_helpers::waitForMotion(w, QStringLiteral("sidebarMotion")); };
    if (side->isHidden()) w.toggleSidebar();
    side->setCurrentTab(SidePanel::Outline);
    QTRY_VERIFY_WITH_TIMEOUT(side->outline()->findChildren<QPushButton*>().size() == 3, 5000);
    waitSidebarMotion();
    w.toggleSidebar();
    waitSidebarMotion();
    pointAtDocument(w);

    const qreal widthBefore = view->document()->textWidth();
    w.toggleSidebar();
    const QPointer<QVariantAnimation> sideAnim = w.findChild<QVariantAnimation*>(QStringLiteral("sidebarMotion"));
    QVERIFY(sideAnim && sideAnim->state() == QAbstractAnimation::Running);
    QVERIFY(side->isVisible() && !side->isFloating());
    QList<QPushButton*> buttons = side->outline()->findChildren<QPushButton*>();
    QCOMPARE(buttons.size(), 3);
    buttons.last()->click();
    const QPointer<QVariantAnimation> anim = view->findChild<QVariantAnimation*>(QStringLiteral("headingScrollAnimation"));
    QVERIFY(anim && anim->state() == QAbstractAnimation::Running);
    QTRY_VERIFY_WITH_TIMEOUT(!sideAnim || sideAnim->state() == QAbstractAnimation::Stopped, 2500);
    waitSidebarMotion();
    QTRY_VERIFY_WITH_TIMEOUT(!anim || anim->state() == QAbstractAnimation::Stopped, 2500);
    waitToolbarMotion();
    QVERIFY2(view->document()->textWidth() < widthBefore,
             qPrintable(QStringLiteral("before=%1 after=%2").arg(widthBefore).arg(view->document()->textWidth())));

    QScrollBar* bar = view->verticalScrollBar();
    auto verifyHeadingVisible = [&](const QString& text, bool expectFloatingMargin) {
      QRect rect;
      for (QTextBlock block = view->document()->begin(); block.isValid(); block = block.next()) {
        if (block.text().trimmed() != text) continue;
        const QRectF docRect = view->document()->documentLayout()->blockBoundingRect(block);
        const QPoint topPt = view->viewport()->mapTo(&w, QPoint(0, qRound(docRect.top() + 32 - bar->value())));
        const QPoint bottomPt = view->viewport()->mapTo(&w, QPoint(0, qRound(docRect.bottom() + 32 - bar->value())));
        rect = QRect(topPt.x(), topPt.y(), qMax(1, qRound(docRect.width())), qMax(1, bottomPt.y() - topPt.y()));
        break;
      }
      int chromeEdge = 0;
      if (toolbar->isVisibleTo(&w))
        chromeEdge = qMax(chromeEdge, toolbar->mapTo(&w, QPoint(0, toolbar->height())).y());
      if (strip && strip->isVisibleTo(&w))
        chromeEdge = qMax(chromeEdge, strip->mapTo(&w, QPoint(0, strip->height())).y());
      const int viewBottom = view->viewport()->mapTo(&w, QPoint(0, view->viewport()->height())).y();
      QVERIFY2(!rect.isEmpty(), qPrintable(text));
      QVERIFY2(rect.top() >= chromeEdge,
               qPrintable(QStringLiteral("%1 top=%2 chromeEdge=%3").arg(text).arg(rect.top()).arg(chromeEdge)));
      QVERIFY2(rect.bottom() <= viewBottom,
               qPrintable(QStringLiteral("%1 bottom=%2 viewBottom=%3").arg(text).arg(rect.bottom()).arg(viewBottom)));
      if (expectFloatingMargin) {
        QVERIFY2(rect.top() - chromeEdge <= 40,
                 qPrintable(QStringLiteral("%1 gap=%2").arg(text).arg(rect.top() - chromeEdge)));
      }
    };
    QVERIFY(w.toolbarHidden());
    verifyHeadingVisible(QStringLiteral("Bottom"), false);

    buttons = side->outline()->findChildren<QPushButton*>();
    buttons.at(1)->click();
    QVERIFY(anim && anim->state() == QAbstractAnimation::Running);
    QTRY_VERIFY_WITH_TIMEOUT(!anim || anim->state() == QAbstractAnimation::Stopped, 2500);
    waitToolbarMotion();
    QVERIFY(!w.toolbarHidden());
    verifyHeadingVisible(QStringLiteral("Middle"), true);
  }

  void ctrlHomeDocksToolbarAndShowsFirstLine_data() {
    QTest::addColumn<bool>("motion");
    QTest::newRow("motion") << true;
    QTest::newRow("reduced-motion") << false;
  }

  void ctrlHomeDocksToolbarAndShowsFirstLine() {
    QFETCH(bool, motion);
    qApp->setProperty("velloraTestSurfaceMotion", motion);
    const auto restoreMotion = qScopeGuard([] { qApp->setProperty("velloraTestSurfaceMotion", QVariant()); });
    QString markdown = QStringLiteral("# Top\n\n");
    for (int i = 0; i < 80; ++i)
      markdown += QStringLiteral("Paragraph %1 with enough text to keep the document scrollable.\n\n").arg(i);
    markdown += QStringLiteral("# Bottom\n\nClosing line.\n");
    const QString path = files_.filePath(QStringLiteral("ctrl-home-autohide.md"));
    write(path, markdown.toUtf8());

    MainWindow w;
    VELLORA_TEST_STEP(test_helpers::openWindowDoc(w, path, QSize(1200, 760), false, 50, true));
    auto* view = w.findChild<DocumentView*>();
    auto* toolbar = w.findChild<Toolbar*>();
    auto* strip = w.findChild<TabStrip*>();
    QVERIFY(view && toolbar);
    const QPair<int, int> topSelection = view->selectionState();
    Preferences prefs;
    prefs.autoHideToolbar = true;
    w.setPreferences(prefs);
    view->setFocus();
    pointAtDocument(w);

    auto waitToolbarMotion = [&] { test_helpers::waitForMotion(w, QStringLiteral("toolbarMotion")); };
    auto topChromeBottom = [&]() -> int {
      int edge = 0;
      if (toolbar->isVisibleTo(&w))
        edge = qMax(edge, toolbar->mapTo(&w, QPoint(0, toolbar->height())).y());
      if (strip && strip->isVisibleTo(&w))
        edge = qMax(edge, strip->mapTo(&w, QPoint(0, strip->height())).y());
      return edge;
    };
    auto verifyTopUnobstructed = [&] {
      const int chromeEdge = topChromeBottom();
      const int viewTop = view->viewport()->mapTo(&w, QPoint(0, 0)).y();
      const int viewBottom = view->viewport()->mapTo(&w, QPoint(0, view->viewport()->height())).y();
      QVERIFY2(viewTop >= chromeEdge,
               qPrintable(QStringLiteral("viewTop=%1 chromeEdge=%2").arg(viewTop).arg(chromeEdge)));
      QTextBlock first = view->document()->begin();
      while (first.isValid() && first.text().trimmed().isEmpty()) first = first.next();
      QVERIFY(first.isValid());
      const QRectF docRect = view->document()->documentLayout()->blockBoundingRect(first);
      const QPoint firstTop = view->viewport()->mapTo(&w, QPoint(0, qRound(docRect.top() + 32 - view->scrollValue())));
      const QPoint firstBottom =
          view->viewport()->mapTo(&w, QPoint(0, qRound(docRect.bottom() + 32 - view->scrollValue())));
      QVERIFY2(firstTop.y() >= chromeEdge,
               qPrintable(QStringLiteral("firstTop=%1 chromeEdge=%2").arg(firstTop.y()).arg(chromeEdge)));
      QVERIFY2(firstBottom.y() <= viewBottom,
               qPrintable(QStringLiteral("firstBottom=%1 viewBottom=%2").arg(firstBottom.y()).arg(viewBottom)));
      const QRect caretLocal = static_cast<const QWidget*>(view)->inputMethodQuery(Qt::ImCursorRectangle).toRect();
      const int caretTop = view->mapTo(&w, caretLocal.topLeft()).y();
      const int caretBottom = view->mapTo(&w, caretLocal.bottomLeft()).y();
      QVERIFY2(caretTop >= chromeEdge && caretBottom <= viewBottom,
               qPrintable(QStringLiteral("caret=[%1,%2] chrome=%3 viewBottom=%4")
                              .arg(caretTop)
                              .arg(caretBottom)
                              .arg(chromeEdge)
                              .arg(viewBottom)));
      QCOMPARE(view->selectionState(), topSelection);
      QCOMPARE(view->document()->findBlock(view->selectionState().second).text().trimmed(), QStringLiteral("Top"));
    };

    QScrollBar* bar = view->verticalScrollBar();
    QVERIFY(bar->maximum() > 4 * toolbar->height());
    auto textTop = [&] { return view->viewport()->mapTo(&w, QPoint(0, 0)).y() - bar->value(); };

    // Normal scroll hide and near-top re-dock keep the visual text position steady.
    const int expectedAfterHide = textTop() - 120;
    bar->setValue(bar->value() + 120);
    waitToolbarMotion();
    QVERIFY(w.toolbarHidden() && !toolbar->isVisibleTo(&w));
    QCOMPARE(textTop(), expectedAfterHide);
    const int expectedAfterDock = view->viewport()->mapTo(&w, QPoint(0, 0)).y() - 10;
    bar->setValue(10);
    waitToolbarMotion();
    QVERIFY(!w.toolbarHidden() && toolbar->isVisibleTo(&w));
    QCOMPARE(textTop(), expectedAfterDock);

    // Hide again, then press Ctrl+Home once: must land at 0 with the bar docked.
    bar->setValue(bar->value() + qMax(200, toolbar->height() * 4));
    waitToolbarMotion();
    QVERIFY(w.toolbarHidden() && !toolbar->isVisibleTo(&w));
    QTest::keyClick(view, Qt::Key_Home, Qt::ControlModifier);
    waitToolbarMotion();
    QVERIFY(!w.toolbarHidden() && toolbar->isVisibleTo(&w));
    QCOMPARE(bar->value(), 0);
    verifyTopUnobstructed();

    // Ctrl+End hides the toolbar; a single Ctrl+Home brings the document top back.
    QTest::keyClick(view, Qt::Key_End, Qt::ControlModifier);
    waitToolbarMotion();
    QVERIFY(w.toolbarHidden() && !toolbar->isVisibleTo(&w));
    QVERIFY(bar->value() > toolbar->height());
    QTest::keyClick(view, Qt::Key_Home, Qt::ControlModifier);
    waitToolbarMotion();
    QVERIFY(!w.toolbarHidden() && toolbar->isVisibleTo(&w));
    QCOMPARE(bar->value(), 0);
    verifyTopUnobstructed();

    // With auto-hide turned off, Ctrl+End -> Ctrl+Home keeps the bar docked at 0.
    Preferences off;
    w.setPreferences(off);
    waitToolbarMotion();
    QTest::keyClick(view, Qt::Key_End, Qt::ControlModifier);
    QVERIFY(!w.toolbarHidden() && toolbar->isVisibleTo(&w));
    QTest::keyClick(view, Qt::Key_Home, Qt::ControlModifier);
    QCOMPARE(bar->value(), 0);
    verifyTopUnobstructed();
  }

  // -------------------------------------------------------------- reading positions

  void externalReloadAcceptsEmptyFiles() {
    const QString path = files_.filePath("empty-external.md");
    write(path, "nonempty\n");
    MainWindow w; w.restoreWorkspace();
    auto p = w.preferences();
    p.externalChange = app_settings::ExternalChange::Reload;
    w.setPreferences(p);
    w.show(); w.openPath(path); waitIdle(w);
    QVERIFY(w.currentDocumentView()->document()->toPlainText().contains("nonempty"));
    write(path, "");
    QTRY_VERIFY(!w.currentDocumentView()->document()->toPlainText().contains("nonempty"));
    waitIdle(w);
    QCOMPARE(test_helpers::windowDraft(w), QString());
  }

  void busyCloseKeepsSettingsVisible() {
    MainWindow w; w.show(); w.openPath(guide_); waitIdle(w);
    QVERIFY(w.exportTo(0, files_.filePath("busy.html")));
    w.openSettings();
    QVERIFY(w.settingsPage());
    QVERIFY(!w.close());
    QVERIFY(w.settingsPage());
    QTRY_VERIFY(!w.exportJob());
  }

  void externalReloadWaitsForPendingFormula() {
    const QString path = files_.filePath("external-formula.md");
    write(path, "Initial $x$ here\n");
    MainWindow w;
    w.restoreWorkspace();
    auto preferences = w.preferences();
    preferences.externalChange = app_settings::ExternalChange::Reload;
    w.setPreferences(preferences);
    w.show();
    w.openPath(path);
    waitIdle(w);
    auto* doc = w.currentDocumentView();
    QVERIFY(doc->editMathAt(doc->document()->toPlainText().indexOf(QChar::ObjectReplacementCharacter)));
    doc->setMathEditorText("x+17");
    write(path, "External $x$ here\n");
    QTest::qWait(1100);
    QVERIFY(doc->mathEditorOpen());
    QVERIFY(doc->document()->toPlainText().contains("Initial"));
    // Cancelling the edit leaves a clean draft; the pending reload must still run.
    doc->commitMathEditor(false);
    QTRY_VERIFY_WITH_TIMEOUT(doc->document()->toPlainText().contains("External"), 5000);
  }

  void readingPositionDefaultsOnAndRestoresAcrossCloseAndWindows() {
    QVERIFY(Preferences().rememberReadingPosition);
    const QByteArray marker("UNIQUE_BODY_MARKER_42");
    const QString docA = files_.filePath(QStringLiteral("rp_a.md"));
    const QString docB = files_.filePath(QStringLiteral("rp_b.md"));
    write(docA, buildLongMarkdown(12, marker));
    write(docB, buildLongMarkdown(4));

    int savedOffset = -1;
    int savedHeading = -1;
    {
      MainWindow w1;
      openRestored(w1, docA);
      auto* view = w1.currentDocumentView();
      auto* bar = view->verticalScrollBar();
      QVERIFY(bar->maximum() > 200);
      bar->setValue(bar->maximum() / 2);
      QCoreApplication::processEvents();
      const auto anchor = view->readingPositionAnchor();
      QVERIFY(!anchor.atTop);
      QVERIFY(anchor.charOffset > 0);
      savedOffset = anchor.charOffset;
      savedHeading = anchor.heading;

      // Switch to another file and back: docA restores without dirtying draft.
      w1.openPath(docB);
      waitIdle(w1);
      QCOMPARE(w1.currentDocumentView()->scrollValue(), 0);
      w1.openPath(docA);
      waitIdle(w1);
      QVERIFY(w1.currentDocumentView()->scrollValue() > 0);
      QVERIFY(!w1.tabDirty(0));
      QVERIFY(qAbs(w1.currentDocumentView()->readingPositionAnchor().charOffset - savedOffset) <= 120);
      w1.close();
    }

    {
      QSettings settings;
      QVERIFY(!settings.contains(QStringLiteral("reading/rememberPosition")));
      QVERIFY(settings.value(QStringLiteral("readingPositions/size")).toInt() >= 1);
      for (const QString& key : settings.allKeys()) {
        QVERIFY2(!key.contains(QString::fromLatin1(marker)), qPrintable(key));
        QVERIFY2(!settings.value(key).toString().contains(QString::fromLatin1(marker)),
                 qPrintable(key));
      }
    }

    // Cross-window restore (new MainWindow instance reading isolated settings).
    MainWindow w2;
    openRestored(w2, docA);
    auto* view2 = w2.currentDocumentView();
    QVERIFY(view2->scrollValue() > 0);
    QVERIFY(!w2.tabDirty(0));
    const auto restored = view2->readingPositionAnchor();
    QVERIFY(qAbs(restored.charOffset - savedOffset) <= 120);
    QCOMPARE(restored.heading, savedHeading);
    w2.close();
  }

  void readingPositionSeparatesModesAndAdaptsToFontAndWidth() {
    const QString path = files_.filePath(QStringLiteral("rp_modes.md"));
    write(path, buildLongMarkdown(16));

    int docOffset = -1;
    int srcOffset = -1;
    {
      MainWindow w1;
      openRestored(w1, path);
      auto* docView = w1.currentDocumentView();
      auto* docBar = docView->verticalScrollBar();
      QVERIFY(docBar->maximum() > 300);
      docBar->setValue(qRound(docBar->maximum() * 0.28));
      QCoreApplication::processEvents();
      docOffset = docView->readingPositionAnchor().charOffset;
      QVERIFY(docOffset > 0);

      w1.showSourceMode();
      waitIdle(w1);
      QTest::qWait(50);
      auto* srcView = w1.currentSourceView();
      auto* srcBar = srcView->verticalScrollBar();
      QVERIFY(srcBar->maximum() > 20);
      srcBar->setValue(qRound(srcBar->maximum() * 0.78));
      QCoreApplication::processEvents();
      srcOffset = srcView->visibleTopOffset();
      QVERIFY(srcOffset > docOffset);
      QVERIFY(!w1.tabDirty(0));
      w1.close();
    }

    // Reopen with larger font and wider window: both modes restore independently.
    MainWindow w2;
    w2.restoreWorkspace();
    Preferences prefs = w2.preferences();
    prefs.textSize = TextSize::Larger;
    w2.setPreferences(prefs);
    w2.resize(1120, 760);
    w2.show();
    w2.openPath(path);
    waitIdle(w2);
    auto* docView2 = w2.currentDocumentView();
    QVERIFY(docView2->scrollValue() > 0);
    QVERIFY(qAbs(docView2->readingPositionAnchor().charOffset - docOffset) <= 120);
    QVERIFY(!w2.tabDirty(0));

    w2.showSourceMode();
    waitIdle(w2);
    auto* srcView2 = w2.currentSourceView();
    QTRY_VERIFY_WITH_TIMEOUT(qAbs(srcView2->visibleTopOffset() - srcOffset) <= 160, 3000);
    QVERIFY(srcView2->visibleTopOffset() > docOffset);
    QVERIFY(!w2.tabDirty(0));
    w2.close();

    // A source-first open must not reset the independent document anchor.
    MainWindow w3;
    openRestored(w3, path, true, QSize(1120, 760));
    QTRY_VERIFY(qAbs(w3.currentSourceView()->visibleTopOffset() - srcOffset) <= 160);
    w3.findChild<Toolbar*>()->modeSwitch()->setCurrent(0);
    waitIdle(w3);
    QVERIFY(w3.currentDocumentView()->isVisible());
    QVERIFY(qAbs(w3.currentDocumentView()->readingPositionAnchor().charOffset - docOffset) <= 180);
    w3.close();
  }

  void readingPositionFollowsMovedSectionsInBothModes() {
    const QString path = files_.filePath(QStringLiteral("rp_moved_sections.md"));
    const QByteArray original = buildLongMarkdown(100);
    const QByteArray prefix = buildLongMarkdown(20).replace("Section", "Inserted");
    const QString docText = QStringLiteral("Section 58 paragraph 2");
    const QString srcText = QStringLiteral("Section 71 paragraph 3");
    bool firstOpen = true;
    // An insertion, removal and a preface that changes no heading ordinals.
    for (const QByteArray& extra : {QByteArray(), prefix, QByteArray(), QByteArray("New preface.\n\n")}) {
      write(path, extra + original);
      MainWindow w;
      openRestored(w, path);
      auto* doc = w.currentDocumentView();
      const auto paragraph = doc->document()->find(docText);
      QVERIFY(!paragraph.isNull());
      if (firstOpen) {
        const auto rect = doc->document()->documentLayout()->blockBoundingRect(paragraph.block());
        doc->setScrollValue(qRound(rect.top()) + 40);
      }
      const auto anchor = doc->readingPositionAnchor();
      QVERIFY(doc->document()->findBlock(anchor.charOffset).text().startsWith(docText));
      w.showSourceMode();
      waitIdle(w);
      auto* src = w.currentSourceView();
      const auto sourceLine = src->document()->find(srcText);
      QVERIFY(!sourceLine.isNull());
      if (firstOpen) src->restoreReadingOffset(sourceLine.block().position());
      QTRY_COMPARE(src->visibleTopOffset(), sourceLine.block().position());
      QVERIFY(!w.tabDirty(0));
      QVERIFY(w.close());
      firstOpen = false;
    }
  }

  void readingPositionAfterEditingHeadingsWithHiddenOutline() {
    const QString path = files_.filePath("edited-headings.md");
    write(path, buildLongMarkdown(30));
    const QString target = "Section 15 paragraph 2";
    {
      MainWindow w;
      openRestored(w, path, true);
      auto* source = w.currentSourceView();
      source->moveCursor(QTextCursor::Start);
      source->insertPlainText("# Intro\n\nIntroduction.\n\n");
      QTest::keyClick(source, Qt::Key_S, Qt::ControlModifier);
      waitIdle(w);
      QTest::keyClick(source, Qt::Key_F6);
      waitIdle(w);
      auto* doc = w.currentDocumentView();
      const auto paragraph = doc->document()->find(target);
      QVERIFY(!paragraph.isNull());
      doc->setScrollValue(qRound(doc->document()->documentLayout()->blockBoundingRect(paragraph.block()).top()) + 40);
      QVERIFY(w.close());
    }
    MainWindow w;
    w.restoreWorkspace();
    w.show();
    w.openPath(path);
    waitIdle(w);
    auto* doc = w.currentDocumentView();
    QVERIFY(doc->document()->findBlock(doc->readingPositionAnchor().charOffset).text().startsWith(target));
  }

  void readingPositionLinkJumpTakesPrecedence() {
    const QString folder = files_.filePath(QStringLiteral("rp_wiki"));
    QVERIFY(QDir().mkpath(folder));
    const QString indexPath = QDir(folder).filePath(QStringLiteral("index.md"));
    const QString targetPath = QDir(folder).filePath(QStringLiteral("target.md"));
    write(indexPath, "Go to [[target#Section 2]].\n");
    write(targetPath, buildLongMarkdown(12));

    {
      MainWindow w1;
      openRestored(w1, targetPath);
      auto* bar = w1.currentDocumentView()->verticalScrollBar();
      bar->setValue(qRound(bar->maximum() * 0.85));
      QCoreApplication::processEvents();
      QVERIFY(w1.currentDocumentView()->currentHeadingIndex() >= 7);
      w1.close();
    }

    MainWindow w2;
    w2.restoreWorkspace();
    w2.resize(900, 700);
    w2.show();
    w2.openFolder(folder);
    QTRY_VERIFY_WITH_TIMEOUT(w2.wikiIndex() && w2.wikiIndex()->ready(), 5000);
    w2.openPath(indexPath);
    waitIdle(w2);
    emit w2.currentDocumentView()->linkActivated(QStringLiteral("vellora-wikilink:target"));
    QTRY_VERIFY_WITH_TIMEOUT(
        FileTreePanel::samePath(w2.documentPath(), targetPath) && !w2.isAsyncBusy() && !w2.hasPendingWikiReveal(),
        5000);
    QVERIFY(w2.currentDocumentView()->currentHeadingIndex() >= 7);
    w2.openPath(indexPath);
    waitIdle(w2);
    emit w2.currentDocumentView()->linkActivated(QStringLiteral("vellora-wikilink:target#Section 2"));
    QTRY_VERIFY_WITH_TIMEOUT(
        FileTreePanel::samePath(w2.documentPath(), targetPath) && !w2.isAsyncBusy() && !w2.hasPendingWikiReveal(),
        5000);
    QTest::qWait(350);
    QVERIFY(w2.currentDocumentView()->currentHeadingIndex() <= 3);
    w2.close();
  }

  void readingPositionDisableStopsReadWriteAndClearsHistory() {
    const QString path = files_.filePath(QStringLiteral("rp_disable.md"));
    write(path, buildLongMarkdown(12));

    {
      MainWindow w1;
      openRestored(w1, path);
      auto* bar = w1.currentDocumentView()->verticalScrollBar();
      bar->setValue(bar->maximum() / 2);
      QCoreApplication::processEvents();
      w1.close();
    }

    {
      QSettings settings;
      QVERIFY(settings.value(QStringLiteral("readingPositions/size")).toInt() >= 1);
    }

    {
      MainWindow w2;
      w2.restoreWorkspace();
      w2.resize(900, 700);
      w2.show();
      w2.openSettings();
      SettingsPage* page = w2.settingsPage();
      QVERIFY(page);
      page->setCurrentCategory(SettingsPage::Interface);
      auto* toggle = page->findChild<ToggleSwitch*>(QStringLiteral("rememberReadingPositionToggle"));
      QVERIFY(toggle);
      QVERIFY(toggle->isChecked());
      toggle->click();
      QVERIFY(!toggle->isChecked());
      QVERIFY(!w2.preferences().rememberReadingPosition);
      w2.closeSettings();

      QSettings settings;
      QVERIFY(settings.contains(QStringLiteral("reading/rememberPosition")));
      QVERIFY(!settings.value(QStringLiteral("reading/rememberPosition")).toBool());
      for (const QString& key : settings.allKeys()) {
        QVERIFY2(!key.startsWith(QStringLiteral("readingPositions/")), qPrintable(key));
      }

      w2.openPath(path);
      waitIdle(w2);
      QCOMPARE(w2.currentDocumentView()->scrollValue(), 0);
      auto* bar = w2.currentDocumentView()->verticalScrollBar();
      bar->setValue(bar->maximum() / 2);
      QCoreApplication::processEvents();
      w2.close();
    }

    {
      QSettings settings;
      for (const QString& key : settings.allKeys()) {
        QVERIFY2(!key.startsWith(QStringLiteral("readingPositions/")), qPrintable(key));
      }
    }

    MainWindow w3;
    openRestored(w3, path);
    QCOMPARE(w3.currentDocumentView()->scrollValue(), 0);
    w3.close();
  }

  void readingPositionCapsHistoryAtHundredFiles() {
    QVector<app_settings::ReadingPosition> entries;
    entries.reserve(120);
    for (int i = 0; i < 120; ++i) {
      app_settings::ReadingPosition entry;
      entry.path = files_.filePath(QStringLiteral("cap_%1.md").arg(i));
      entry.hasDocument = true;
      entry.docSegment = i;
      entry.docSegmentFraction = 0.5;
      entry.docRatio = 0.5;
      entry.updatedAt = 1000 + i;
      entries.append(entry);
    }
    QSettings settings;
    app_settings::saveReadingPositions(settings, entries);
    const auto loaded = app_settings::loadReadingPositions(settings);
    QCOMPARE(loaded.size(), app_settings::kMaxReadingPositions);
    QVERIFY(loaded.first().path.endsWith(QStringLiteral("cap_119.md")));
    QVERIFY(loaded.last().path.endsWith(QStringLiteral("cap_20.md")));
    for (const auto& entry : loaded) {
      QVERIFY(entry.docSegment >= 20);
    }
  }

  void readingPositionFollowsRenamedFileAndFolder() {
    const QString folder = files_.filePath("old-folder");
    const QString old = folder + "/old.md";
    const QString next = files_.filePath("new-folder/new.md");
    write(old, buildLongMarkdown(20));
    const QString other = files_.filePath("other.md");
    write(other, "Other\n");
    {
      MainWindow w;
      w.restoreWorkspace();
      w.show();
      w.openPath(old);
      waitIdle(w);
      w.currentDocumentView()->setScrollValue(1200);
      w.openPath(other);
      waitIdle(w);
      QVERIFY(w.renameEntry(old, "new.md").value("ok").toBool());
      QVERIFY(w.renameEntry(folder, "new-folder").value("ok").toBool());
      QVERIFY(w.close());
    }
    write(old, buildLongMarkdown(20));
    MainWindow w;
    w.restoreWorkspace();
    w.show();
    w.openPath(next);
    waitIdle(w);
    QVERIFY(w.currentDocumentView()->scrollValue() > 1000);
    w.openPath(old);
    waitIdle(w);
    QCOMPARE(w.currentDocumentView()->scrollValue(), 0);
  }

  void readingPositionMultiTabAndRestartRestore() {
    const QString tabA = files_.filePath(QStringLiteral("rp_tab_a.md"));
    const QString tabB = files_.filePath(QStringLiteral("rp_tab_b.md"));
    write(tabA, buildLongMarkdown(12));
    write(tabB, buildLongMarkdown(12));

    int offsetA = -1;
    int offsetB = -1;
    {
      MainWindow w1;
      w1.restoreWorkspace();
      Preferences prefs = w1.preferences();
      prefs.restoreLastFile = true;
      w1.setPreferences(prefs);
      w1.resize(900, 700);
      w1.show();
      w1.openPath(tabA);
      waitIdle(w1);
      auto* barA = w1.currentDocumentView()->verticalScrollBar();
      barA->setValue(qRound(barA->maximum() * 0.35));
      QCoreApplication::processEvents();
      offsetA = w1.currentDocumentView()->readingPositionAnchor().charOffset;
      QVERIFY(offsetA > 0);

      w1.openPathInNewTab(tabB);
      waitIdle(w1);
      auto* barB = w1.currentDocumentView()->verticalScrollBar();
      barB->setValue(qRound(barB->maximum() * 0.70));
      QCoreApplication::processEvents();
      offsetB = w1.currentDocumentView()->readingPositionAnchor().charOffset;
      QVERIFY(offsetB > offsetA);

      w1.activateTab(0);
      QCoreApplication::processEvents();
      w1.close();
    }

    // Returning to A without scrolling makes it the most recently read file.
    QSettings settings;
    const auto history = app_settings::loadReadingPositions(settings);
    QVERIFY(history.size() >= 2);
    QVERIFY(FileTreePanel::samePath(history.first().path, tabA));

    MainWindow w2;
    w2.restoreWorkspace();
    w2.resize(900, 700);
    w2.show();
    QVERIFY(w2.openLastFile());
    QTRY_COMPARE_WITH_TIMEOUT(w2.tabCount(), 2, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(FileTreePanel::samePath(w2.documentPath(), tabA) && !w2.isAsyncBusy(), 5000);
    QVERIFY(!w2.tabDirty(0));
    QVERIFY(!w2.tabDirty(1));
    QVERIFY(qAbs(w2.currentDocumentView()->readingPositionAnchor().charOffset - offsetA) <= 120);

    w2.activateTab(1);
    QCoreApplication::processEvents();
    QVERIFY(FileTreePanel::samePath(w2.documentPath(), tabB));
    QVERIFY(qAbs(w2.currentDocumentView()->readingPositionAnchor().charOffset - offsetB) <= 120);
    w2.close();
  }

  void readingPositionSourceSoftWrapRepeatedRestoreIsStable() {
    QByteArray longWrapped;
    for (int i = 0; i < 40; ++i) {
      longWrapped += "Paragraph " + QByteArray::number(i) + " ";
      longWrapped += QByteArray("soft wrapping prose repeats across many visual lines without hard breaks ").repeated(7);
      longWrapped += "\n\n";
    }
    const QString text = QString::fromUtf8(longWrapped);
    const QString path = files_.filePath(QStringLiteral("rp_softwrap.md"));
    write(path, longWrapped);

    // Standalone SourceView: inverse/idempotent round-trip, no cursor or focus side effects,
    // and stability across width/font-size changes.
    {
      QWidget host;
      auto* layout = new QVBoxLayout(&host);
      auto* focusHolder = new QLineEdit(&host);
      auto* src = new SourceView(&host);
      layout->addWidget(focusHolder);
      layout->addWidget(src);
      host.resize(840, 680);
      host.show();
      src->setMarkdown(text);
      QCoreApplication::processEvents();

      QScrollBar* bar = src->verticalScrollBar();
      QVERIFY(bar->maximum() > 40);
      const QTextBlock sampleBlock = src->document()->findBlockByNumber(16);
      QVERIFY(sampleBlock.isValid());
      // Move inside a soft-wrapped block (not at its first line).
      if (auto* plain = qobject_cast<QPlainTextDocumentLayout*>(src->document()->documentLayout())) {
        for (QTextBlock b = src->document()->begin(); b.isValid(); b = b.next()) {
          plain->ensureBlockLayout(b);
          if (b == sampleBlock) break;
        }
      }
      QVERIFY(sampleBlock.layout()->lineCount() >= 3);
      const int targetLine = sampleBlock.firstLineNumber() + 2;
      bar->setValue(targetLine);
      QCoreApplication::processEvents();

      const int savedOffset = src->visibleTopOffset();
      const int savedBarValue = bar->value();
      QVERIFY(savedOffset > sampleBlock.position());
      QCOMPARE(savedBarValue, targetLine);

      for (int repeat = 0; repeat < 5; ++repeat) {
        src->setMarkdown(text);
        QTextCursor kept(src->document());
        kept.setPosition(17);
        kept.setPosition(29, QTextCursor::KeepAnchor);
        src->setTextCursor(kept);
        focusHolder->setFocus();
        QCoreApplication::processEvents();
        QWidget* const focusedBefore = QApplication::focusWidget();

        src->restoreReadingOffset(savedOffset);
        QCOMPARE(src->visibleTopOffset(), savedOffset);
        QCOMPARE(bar->value(), savedBarValue);
        QCOMPARE(src->textCursor().anchor(), 17);
        QCOMPARE(src->textCursor().position(), 29);
        QCOMPARE(QApplication::focusWidget(), focusedBefore);
        QVERIFY(!src->hasFocus());
      }

      // Change width and font scale: restored visual line still contains savedOffset,
      // and subsequent save/restore cycles remain strictly idempotent.
      theme::setTextScale(1.25);
      src->applyTextSize();
      host.resize(620, 680);
      QCoreApplication::processEvents();
      src->restoreReadingOffset(savedOffset);
      const int scaledOffset = src->visibleTopOffset();
      const int scaledBarValue = bar->value();
      const QTextBlock scaledBlock = src->document()->findBlock(savedOffset);
      const QTextLine scaledLine = scaledBlock.layout()->lineForTextPosition(savedOffset - scaledBlock.position());
      QVERIFY(scaledLine.isValid());
      QCOMPARE(scaledOffset, scaledBlock.position() + scaledLine.textStart());
      src->restoreReadingOffset(scaledOffset);
      QCOMPARE(src->visibleTopOffset(), scaledOffset);
      QCOMPARE(bar->value(), scaledBarValue);
      theme::setTextScale(1.0);
    }

    // Repeated fresh-window reopen cycles must never drift upward by a visual line.
    int initialOffset = -1;
    {
      MainWindow w1;
      openRestored(w1, path, true);
      auto* src = w1.currentSourceView();
      auto* bar = src->verticalScrollBar();
      QVERIFY(bar->maximum() > 50);
      bar->setValue(bar->maximum() / 2);
      QCoreApplication::processEvents();
      const QTextBlock topBlock = src->document()->findBlockByLineNumber(bar->value());
      QVERIFY(topBlock.isValid());
      initialOffset = src->visibleTopOffset();
      if (bar->value() == topBlock.firstLineNumber()) {
        bar->setValue(bar->value() + 1);
        QCoreApplication::processEvents();
        initialOffset = src->visibleTopOffset();
      }
      QVERIFY(initialOffset > 0);
      QVERIFY(!w1.tabDirty(0));
      w1.close();
    }

    for (int cycle = 0; cycle < 4; ++cycle) {
      MainWindow w;
      openRestored(w, path, true);
      auto* src = w.currentSourceView();
      QTRY_COMPARE_WITH_TIMEOUT(src->visibleTopOffset(), initialOffset, 3000);
      QVERIFY(!w.tabDirty(0));
      w.close();

      QSettings settings;
      const auto entries = app_settings::loadReadingPositions(settings);
      QCOMPARE(entries.size(), 1);
      QVERIFY(entries.first().hasSource);
      QCOMPARE(entries.first().sourceOffset, initialOffset);
    }
  }

  void readingPositionDistinguishesExplicitSourceTopFromUnvisited() {
    const QString docOnlyTop = files_.filePath(QStringLiteral("rp_doc_only_top.md"));
    const QString srcOnlyTop = files_.filePath(QStringLiteral("rp_src_only_top.md"));
    const QString unvisitedSrc = files_.filePath(QStringLiteral("rp_unvisited_src.md"));
    const QString explicitSrcTop = files_.filePath(QStringLiteral("rp_explicit_src_top.md"));
    const QByteArray body = buildLongMarkdown(16);
    write(docOnlyTop, body);
    write(srcOnlyTop, body);
    write(unvisitedSrc, body);
    write(explicitSrcTop, body);

    // Opening at top (document-only or source-only) must not write history.
    {
      MainWindow w;
      openRestored(w, docOnlyTop);
      QCOMPARE(w.currentDocumentView()->scrollValue(), 0);
      w.close();
    }
    {
      MainWindow w;
      openRestored(w, srcOnlyTop, true);
      QCOMPARE(w.currentSourceView()->verticalScrollBar()->value(), 0);
      w.close();
    }
    {
      QSettings settings;
      QVERIFY(app_settings::loadReadingPositions(settings).isEmpty());
    }

    // Never-visited source maps from the saved 60% document position.
    {
      MainWindow w1;
      openRestored(w1, unvisitedSrc);
      auto* docBar = w1.currentDocumentView()->verticalScrollBar();
      QVERIFY(docBar->maximum() > 200);
      docBar->setValue(qRound(docBar->maximum() * 0.60));
      QCoreApplication::processEvents();
      w1.close();
    }
    {
      QSettings settings;
      const auto entries = app_settings::loadReadingPositions(settings);
      QCOMPARE(entries.size(), 1);
      QVERIFY(entries.first().hasDocument);
      QVERIFY(!entries.first().hasSource);
    }
    {
      MainWindow w2;
      openRestored(w2, unvisitedSrc);
      QVERIFY(w2.currentDocumentView()->scrollValue() > 0);
      w2.showSourceMode();
      waitIdle(w2);
      QTRY_VERIFY_WITH_TIMEOUT(w2.currentSourceView()->verticalScrollBar()->value() > 0, 3000);
      w2.close();
    }

    // Explicit source top after viewing document at 60% must persist across restart.
    int savedDocOffset = -1;
    {
      MainWindow w1;
      openRestored(w1, explicitSrcTop);
      auto* docBar = w1.currentDocumentView()->verticalScrollBar();
      QVERIFY(docBar->maximum() > 200);
      docBar->setValue(qRound(docBar->maximum() * 0.60));
      QCoreApplication::processEvents();
      savedDocOffset = w1.currentDocumentView()->readingPositionAnchor().charOffset;
      QVERIFY(savedDocOffset > 0);

      w1.showSourceMode();
      waitIdle(w1);
      QTRY_VERIFY_WITH_TIMEOUT(w1.currentSourceView()->verticalScrollBar()->value() > 0, 3000);
      w1.currentSourceView()->verticalScrollBar()->setValue(0);
      QCoreApplication::processEvents();
      QCOMPARE(w1.currentSourceView()->visibleTopOffset(), 0);
      w1.close();
    }
    {
      QSettings settings;
      const auto entries = app_settings::loadReadingPositions(settings);
      bool found = false;
      for (const auto& entry : entries) {
        if (FileTreePanel::samePath(entry.path, explicitSrcTop)) {
          found = true;
          QVERIFY(entry.hasDocument);
          QVERIFY(entry.hasSource);
          QCOMPARE(entry.sourceOffset, 0);
          QCOMPARE(entry.sourceRatio, 0.0);
        }
      }
      QVERIFY(found);
    }
    {
      MainWindow w2;
      openRestored(w2, explicitSrcTop);
      QVERIFY(w2.currentDocumentView()->scrollValue() > 0);
      QVERIFY(qAbs(w2.currentDocumentView()->readingPositionAnchor().charOffset - savedDocOffset) <= 120);

      w2.showSourceMode();
      waitIdle(w2);
      QTest::qWait(50);
      QCOMPARE(w2.currentSourceView()->verticalScrollBar()->value(), 0);
      QCOMPARE(w2.currentSourceView()->visibleTopOffset(), 0);
      w2.close();
    }
    {
      QSettings settings;
      const auto entries = app_settings::loadReadingPositions(settings);
      bool found = false;
      for (const auto& entry : entries) {
        if (FileTreePanel::samePath(entry.path, explicitSrcTop)) {
          found = true;
          QVERIFY(entry.hasDocument);
          QVERIFY(entry.hasSource);
          QCOMPARE(entry.sourceOffset, 0);
          QCOMPARE(entry.sourceRatio, 0.0);
        }
      }
      QVERIFY(found);
    }

    // Returning document mode to top clears the now-empty entry.
    {
      MainWindow w3;
      openRestored(w3, explicitSrcTop);
      w3.currentDocumentView()->verticalScrollBar()->setValue(0);
      QCoreApplication::processEvents();
      w3.close();
    }
    {
      QSettings settings;
      for (const auto& entry : app_settings::loadReadingPositions(settings)) {
        QVERIFY(!FileTreePanel::samePath(entry.path, explicitSrcTop));
      }
    }
  }

};

QTEST_MAIN(SettingsRegressions)
#include "settings_regressions.moc"
