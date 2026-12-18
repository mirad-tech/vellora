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

bool isChineseTag(const QString& tag) {
  return primarySubtag(tag) == QStringLiteral("zh");
}

Language choose(const QStringList& uiLanguages, const QString& override) {
  const QString forced = primarySubtag(override);
  if (forced == QStringLiteral("zh")) return Language::Chinese;
  if (forced == QStringLiteral("en")) return Language::English;
  return !uiLanguages.isEmpty() && isChineseTag(uiLanguages.first()) ? Language::Chinese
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
  if (language == Language::Chinese) {
    // Qt's own widgets (the text-field context menu) speak English unless
    // given its catalogue; vellora.pro embeds it under :/i18n. Builds without
    // it (the test binaries) keep Qt's English, which is not an error here.
    auto* qt = new QTranslator(&app);
    qt->setObjectName(qtName);
    if (qt->load(QStringLiteral(":/i18n/qtbase_zh_CN.qm")))
      QCoreApplication::installTranslator(qt);
    else
      delete qt;
    // What that catalogue misses since Qt changed the source text (the file
    // dialog's "&Look in:"); installed last, so it is asked first.
    auto* extra = new QTranslator(&app);
    extra->setObjectName(qtExtraName);
    if (extra->load(QStringLiteral(":/i18n/qt_extra_zh_CN.qm")))
      QCoreApplication::installTranslator(extra);
    else
      delete extra;
    return true;
  }
  // Embedded by vellora.pro (CONFIG += lrelease embed_translations).
  auto* translator = new QTranslator(&app);
  translator->setObjectName(name);
  if (!translator->load(QStringLiteral(":/i18n/vellora_en.qm"))) {
    delete translator;
    return false;
  }
  QCoreApplication::installTranslator(translator);
  return true;
}

}  // namespace ui_language
