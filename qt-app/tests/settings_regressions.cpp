#include <QtTest>
#include <QtWidgets>
#include <QNetworkAccessManager>

#include "app_settings.h"
#include "bridge.h"
#include "chrome.h"
#include "document_view.h"
#include "main_window.h"
#include "settings_dialog.h"
#include "theme.h"
#include "ui_language.h"
#include "ui_text.h"
#include "update_check.h"

using app_settings::LanguageChoice;
using app_settings::Preferences;
using app_settings::ThemeChoice;

// Settings (0.2.0): theme, top bar auto-hide, UI language, update check and
// About. Defaults must reproduce the earlier behaviour exactly, changes apply
// at once and persist through app_settings (Vellora.ini when portable).
// VELLORA_SETTINGS_SHOTS=<folder> saves screenshots of the dialog and bar.
class SettingsRegressions : public QObject {
  Q_OBJECT
  QTemporaryDir files_;
  QTemporaryDir settingsDir_;
  QString guide_;
  QSettings::Format format_ = QSettings::NativeFormat;

  static void write(const QString& path, const QByteArray& bytes) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) qFatal("fixture folder");
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
      qFatal("fixture write");
  }
  static void waitIdle(MainWindow& w) {
    QElapsedTimer timer;
    timer.start();
    while (w.isAsyncBusy() && timer.elapsed() < 10000) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    QTest::qWait(50);
  }
  static QToolButton* named(QWidget* parent, const QString& name) {
    for (auto* button : parent->findChildren<QToolButton*>()) {
      if (button->accessibleName() == name) return button;
    }
    return nullptr;
  }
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
    const QString folder = qEnvironmentVariable("VELLORA_SETTINGS_SHOTS");
    if (folder.isEmpty()) return;
    QDir().mkpath(folder);
    QCoreApplication::processEvents();
    widget->grab().save(QDir(folder).filePath(name + QStringLiteral(".png")));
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
    for (auto* control : root->findChildren<SegmentedControl*>()) {
      if (!control->isVisibleTo(root)) continue;
      const QFontMetrics metrics(theme::uiFont(12, QFont::Medium));
      const int segment = (control->width() - 2) / control->count();
      for (int i = 0; i < control->count(); ++i) {
        if (metrics.horizontalAdvance(control->label(i)) + 8 > segment)
          problems << QStringLiteral("segment %1 needs %2px, has %3px")
                          .arg(control->label(i)).arg(metrics.horizontalAdvance(control->label(i)) + 8).arg(segment);
      }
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
    QApplication::setFont(theme::uiFont(14));
    QApplication::setStyle(QStringLiteral("Fusion"));
    QApplication::setPalette(theme::appPalette(QApplication::style()->standardPalette()));
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, qApp, [] {
      QApplication::setPalette(theme::appPalette(QApplication::style()->standardPalette()));
    });
    guide_ = files_.filePath(QStringLiteral("guide.md"));
    QByteArray text = "# Guide\n\n";
    for (int i = 0; i < 80; ++i) text += "Paragraph " + QByteArray::number(i) + " of the reading test.\n\n";
    write(guide_, text);
  }
  void cleanupTestCase() { QSettings::setDefaultFormat(format_); }
  void init() {
    clearStore();
    theme::setMode(theme::Mode::System);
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
                   !key.startsWith(QStringLiteral("updates/")) && key != QStringLiteral("toolbar/autoHide"),
               qPrintable(key));
    }
  }

  void unknownStoredValuesReadAsDefaults() {
    QSettings settings;
    settings.setValue(QStringLiteral("appearance/theme"), QStringLiteral("purple"));
    settings.setValue(QStringLiteral("ui/language"), QStringLiteral("fr"));
    QCOMPARE(app_settings::loadPreferences(settings), Preferences());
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

  // -------------------------------------------------------------- dialog

  void gearAndShortcutOpenSettings() {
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
    QVERIFY(gear->toolTip().contains(QStringLiteral("Ctrl+,")));

    gear->click();
    QVERIFY(w.settingsDialog());
    QVERIFY(w.settingsDialog()->isVisible());
    QVERIFY(w.settingsDialog()->isAncestorOf(QApplication::focusWidget()));
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    QTRY_VERIFY(!w.settingsDialog());

    w.activateWindow();
    w.setFocus();
    ctrlComma(&w);
    QTRY_VERIFY(w.settingsDialog());
    // Window shortcuts stay inert behind it; Ctrl+, does not open a second one.
    SettingsDialog* first = w.settingsDialog();
    ctrlComma(QApplication::focusWidget());
    QCOMPARE(w.settingsDialog(), first);
    w.settingsDialog()->findChild<QPushButton*>(QStringLiteral("doneButton"))->click();
    QTRY_VERIFY(!w.settingsDialog());
  }

  void dialogChangesApplyImmediatelyAndReset() {
    MainWindow w;
    w.resize(900, 700);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    w.openSettings();
    SettingsDialog* dialog = w.settingsDialog();
    QVERIFY(dialog);
    auto* themeChoice = dialog->findChild<SegmentedControl*>(QStringLiteral("themeChoice"));
    auto* autoHide = dialog->findChild<ToggleSwitch*>(QStringLiteral("autoHideToggle"));
    auto* startup = dialog->findChild<ToggleSwitch*>(QStringLiteral("startupCheckToggle"));
    auto* language = dialog->findChild<SegmentedControl*>(QStringLiteral("languageChoice"));
    QVERIFY(themeChoice && autoHide && startup && language);
    QCOMPARE(themeChoice->accessibleName(), ui::tr("主题"));
    QCOMPARE(language->accessibleName(), ui::tr("界面语言"));
    QVERIFY(!autoHide->accessibleName().isEmpty());
    QVERIFY(!startup->accessibleName().isEmpty());
    QCOMPARE(themeChoice->current(), 0);
    QVERIFY(!autoHide->isChecked());
    QVERIFY(!startup->isChecked());

    // Keyboard: Right picks the next theme, applied at once.
    themeChoice->setFocus();
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Right);
    QCOMPARE(themeChoice->current(), 1);
    QCOMPARE(w.preferences().theme, ThemeChoice::Light);
    QCOMPARE(theme::mode(), theme::Mode::Light);
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Right);
    QCOMPARE(w.preferences().theme, ThemeChoice::Dark);
    QVERIFY(theme::isDark());
    autoHide->setFocus();
    QTest::keyClick(autoHide, Qt::Key_Space);
    QVERIFY(w.preferences().autoHideToolbar);
    startup->click();
    QVERIFY(w.preferences().checkUpdatesAtStartup);

    // Language changes wait for a restart and say so.
    auto* hint = dialog->findChild<QLabel*>(QStringLiteral("languageHint"));
    QVERIFY(hint->isHidden());
    const bool english = ui_language::applied() == ui_language::Language::English;
    language->setCurrent(english ? 1 : 2);
    QCOMPARE(w.preferences().language, english ? LanguageChoice::Chinese : LanguageChoice::English);
    if (qEnvironmentVariable("VELLORA_LANG").isEmpty()) QVERIFY(!hint->isHidden());

    // Tab stays inside the dialog.
    for (int i = 0; i < 20; ++i) {
      QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
      QVERIFY(dialog->isAncestorOf(QApplication::focusWidget()));
    }

    dialog->findChild<QPushButton*>(QStringLiteral("resetButton"))->click();
    QCOMPARE(w.preferences(), Preferences());
    QCOMPARE(themeChoice->current(), 0);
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
    w.resize(900, 700);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.openPath(guide_);
    waitIdle(w);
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
    w.resize(900, 700);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.openPath(guide_);
    waitIdle(w);
    auto* view = w.findChild<DocumentView*>();
    auto* toolbar = w.findChild<Toolbar*>();
    view->setFocus();
    const QPoint viewportBefore = view->viewport()->mapTo(&w, QPoint(0, 0));
    Preferences prefs;
    prefs.autoHideToolbar = true;
    w.setPreferences(prefs);
    pointAtDocument(w);
    shot(&w, QStringLiteral("topbar-shown"));

    // Scrolling down hides it; the document does not move.
    view->verticalScrollBar()->setValue(view->verticalScrollBar()->value() + 120);
    QVERIFY(w.toolbarHidden());
    QTest::qWait(400);
    QCOMPARE(view->viewport()->mapTo(&w, QPoint(0, 0)), viewportBefore);
    QCOMPARE(toolbar->geometry().height() > 0, true);
    shot(&w, QStringLiteral("topbar-hidden"));
    // Scrolling up shows it.
    view->verticalScrollBar()->setValue(view->verticalScrollBar()->value() - 40);
    QVERIFY(!w.toolbarHidden());
    // Idle for ~2.5 s hides it.
    QTRY_VERIFY_WITH_TIMEOUT(w.toolbarHidden(), 4000);
    // Alt shows it.
    QTest::keyClick(view, Qt::Key_Alt);
    QVERIFY(!w.toolbarHidden());
    // The pointer reaching the bar shows it.
    w.autoHideToolbarNow();
    QVERIFY(w.toolbarHidden());
    QEvent enter(QEvent::Enter);
    QCoreApplication::sendEvent(toolbar, &enter);
    QVERIFY(!w.toolbarHidden());
    QCOMPARE(view->viewport()->mapTo(&w, QPoint(0, 0)), viewportBefore);

    // Source mode never hides it.
    w.showSourceMode();
    waitIdle(w);
    w.autoHideToolbarNow();
    QVERIFY(!w.toolbarHidden());

    // Turning the setting off shows the bar with no effect left behind.
    Preferences off;
    w.setPreferences(off);
    QVERIFY(!w.toolbarHidden());
    QTRY_VERIFY(toolbar->graphicsEffect() == nullptr);
  }

  void autoHideWaitsForUnsavedChangesAndComposition() {
    MainWindow w;
    w.resize(900, 700);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.openPath(guide_);
    waitIdle(w);
    Preferences prefs;
    prefs.autoHideToolbar = true;
    w.setPreferences(prefs);
    pointAtDocument(w);
    auto* view = w.findChild<DocumentView*>();
    view->setFocus();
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

  // -------------------------------------------------------------- screenshots

  void dialogTextFitsInBothLanguagesAndThemes() {
    const QStringList languages{QStringLiteral("zh"), QStringLiteral("en")};
    for (const QString& tag : languages) {
      QVERIFY(ui_language::apply(*qApp, tag == QStringLiteral("en") ? ui_language::Language::English
                                                                    : ui_language::Language::Chinese));
      for (const auto mode : {theme::Mode::Light, theme::Mode::Dark}) {
        theme::setMode(mode);
        MainWindow w;
        w.resize(900, 760);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.openPath(guide_);
        waitIdle(w);
        w.openSettings();
        SettingsDialog* dialog = w.settingsDialog();
        QVERIFY(dialog);
        dialog->setUpdateState(SettingsDialog::UpdateState::NewVersion, QStringLiteral("0.3.0"),
                               update_check::releasesPage());
        QCoreApplication::processEvents();
        const QString name = QStringLiteral("settings-%1-%2")
                                 .arg(tag, mode == theme::Mode::Dark ? QStringLiteral("dark")
                                                                     : QStringLiteral("light"));
        const QStringList problems = clipped(dialog);
        QVERIFY2(problems.isEmpty(), qPrintable(name + QStringLiteral(": ") + problems.join(QStringLiteral("; "))));
        // The card fits in the window.
        QVERIFY(QRect(QPoint(0, 0), w.size()).contains(dialog->geometry()));
        shot(&w, name);
        // Narrowest window: the body scrolls instead of clipping.
        w.resize(640, 400);
        QCoreApplication::processEvents();
        QTest::qWait(30);
        QVERIFY(QRect(QPoint(0, 0), w.size()).contains(dialog->geometry()));
        QVERIFY2(clipped(dialog).isEmpty(), qPrintable(clipped(dialog).join(QStringLiteral("; "))));
        shot(&w, name + QStringLiteral("-small"));
        w.closeSettings();
        // The notice a startup check shows for a newer version.
        if (mode == theme::Mode::Light) {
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
};

QTEST_MAIN(SettingsRegressions)
#include "settings_regressions.moc"
