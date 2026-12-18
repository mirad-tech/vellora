#include "ui_language.h"

#include <QCoreApplication>
#include <QLocale>
#include <QTranslator>

#include "bridge.h"

namespace ui_language {

namespace {

QString primarySubtag(const QString& tag) {
  // "zh-Hant-TW", "zh_TW.UTF-8" and "zh@stroke" all start with the language.
  const QString trimmed = tag.trimmed().toLower();
  qsizetype end = 0;
  while (end < trimmed.size() && trimmed.at(end).isLetter())
    ++end;
  return trimmed.left(end);
}

Language appliedLanguage = Language::Chinese;

}  // namespace

Language choose(const QStringList& uiLanguages, const QString& override) {
  const QString forced = primarySubtag(override);
  if (forced == QStringLiteral("zh")) return Language::Chinese;
  if (forced == QStringLiteral("en")) return Language::English;
  return !uiLanguages.isEmpty() && primarySubtag(uiLanguages.first()) == QStringLiteral("zh")
             ? Language::Chinese
             : Language::English;
}

Language startupChoice(const QString& preference) {
  const QString forced = qEnvironmentVariable("VELLORA_LANG");
  const QString subtag = primarySubtag(forced);
  const bool pinned = subtag == QStringLiteral("zh") || subtag == QStringLiteral("en");
  return choose(QLocale::system().uiLanguages(), pinned ? forced : preference);
}

Language applied() { return appliedLanguage; }

QString tag(Language language) {
  return language == Language::English ? QStringLiteral("en") : QStringLiteral("zh");
}

bool apply(QCoreApplication& app, Language language) {
  bridge::setLanguage(tag(language));
  appliedLanguage = language;
  // Dates and numbers Qt formats itself (the file dialog's Date Modified
  // column) follow the interface language when it differs from the system's.
  const QLocale::Language wanted = language == Language::English ? QLocale::English : QLocale::Chinese;
  if (QLocale::system().language() == wanted) QLocale::setDefault(QLocale::system());
  else if (language == Language::English) QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
  else QLocale::setDefault(QLocale(QLocale::Chinese, QLocale::China));
  // Applying again replaces the previous choice, so tests can switch languages.
  const QString name = QStringLiteral("vellora-english");
  const QString qtName = QStringLiteral("qt-chinese");
  const QString qtExtraName = QStringLiteral("qt-chinese-extra");
  for (const QString& old : {name, qtName, qtExtraName}) {
    if (auto* previous = app.findChild<QTranslator*>(old, Qt::FindDirectChildrenOnly)) {
      QCoreApplication::removeTranslator(previous);
      delete previous;
    }
  }
  // Embedded by vellora.pro under :/i18n. For Chinese, Qt's own catalogue
  // (text-field context menus) may be absent in test binaries, which is fine.
  const bool chinese = language == Language::Chinese;
  auto* translator = new QTranslator(&app);
  translator->setObjectName(chinese ? qtName : name);
  const bool loaded = translator->load(chinese ? QStringLiteral(":/i18n/qtbase_zh_CN.qm")
                                               : QStringLiteral(":/i18n/vellora_en.qm"));
  if (loaded) QCoreApplication::installTranslator(translator);
  else delete translator;
  if (chinese) {
    // What Qt's catalogue misses since Qt changed the source text (the file
    // dialog's "&Look in:"); installed last, so it is asked first.
    auto* extra = new QTranslator(&app);
    extra->setObjectName(qtExtraName);
    if (extra->load(QStringLiteral(":/i18n/qt_extra_zh_CN.qm"))) QCoreApplication::installTranslator(extra);
    else delete extra;
  }
  return chinese || loaded;
}

}  // namespace ui_language
