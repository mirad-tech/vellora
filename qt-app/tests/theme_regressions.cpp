#include <QtWidgets>
#include <QtTest>
#include <cmath>

#include "bridge.h"
#include "chrome.h"
#include "code_highlight.h"
#include "document_view.h"
#include "main_window.h"
#include "source_view.h"
#include "theme.h"
#include "test_helpers.h"

namespace {

using test_helpers::countColor;
using test_helpers::countNearColor;

double relativeLuminance(const QColor& colour) {
  auto channel = [](double value) {
    return value <= 0.03928 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * channel(colour.redF()) + 0.7152 * channel(colour.greenF()) +
         0.0722 * channel(colour.blueF());
}

double contrastRatio(const QColor& a, const QColor& b) {
  const double l1 = relativeLuminance(a);
  const double l2 = relativeLuminance(b);
  return (qMax(l1, l2) + 0.05) / (qMin(l1, l2) + 0.05);
}

int countColour(const QImage& image, const QColor& target) { return countColor(image, target); }
int countNearColour(const QImage& image, const QColor& target, int tolerance = 40) {
  return countNearColor(image, target, tolerance);
}

QByteArray accentCounts(const QImage& image) {
  return QStringLiteral("exact accent pixels: %1, near accent pixels: %2")
      .arg(countColour(image, theme::accent()))
      .arg(countNearColour(image, theme::accent()))
      .toUtf8();
}

void setScheme(Qt::ColorScheme scheme) { test_helpers::setTestColorScheme(scheme); }

}  // namespace

class ThemeRegressions : public QObject {
  Q_OBJECT
  QTemporaryDir files_;

  QString fixture(const QByteArray& content, const QString& name = QStringLiteral("theme.md")) {
    const QString path = files_.filePath(name);
    test_helpers::writeBytes(path, content);
    return path;
  }

 private slots:
  void initTestCase() { QVERIFY(files_.isValid()); }
  void cleanup() { test_helpers::resetTestColorScheme(); }

  void darkAndLightTokensHaveDistinctAccessiblePalettes() {
    setScheme(Qt::ColorScheme::Light);
    QVERIFY(!theme::isDark());
    const QColor lightBg = theme::bg();
    const QColor lightSurface = theme::surface();
    const QColor lightRaised = theme::raised();
    const QColor lightText = theme::text();
    const QColor lightSelection = theme::selectionBg();

    setScheme(Qt::ColorScheme::Dark);
    QVERIFY(theme::isDark());
    QCOMPARE(theme::bg(), QColor("#0b0b0b"));
    QCOMPARE(theme::surface(), QColor("#151515"));
    QCOMPARE(theme::raised(), QColor("#1a1a19"));
    QCOMPARE(theme::text(), QColor("#ededeb"));
    // The CDS dark ramp: surface-0/1/2 and the popover, secondary and muted text.
    QCOMPARE(theme::popover(), QColor("#2c2c2a"));
    QCOMPARE(theme::muted(), QColor("#c3c2b7"));
    QCOMPARE(theme::faint(), QColor("#898781"));
    QVERIFY(theme::bg() != lightBg);
    QVERIFY(theme::surface() != lightSurface);
    QVERIFY(theme::raised() != lightRaised);
    QVERIFY(theme::text() != lightText);
    QVERIFY(theme::selectionBg() != lightSelection);
    QVERIFY(theme::selectionBg() != theme::hit());
    QVERIFY(theme::selectionBg() != theme::searchCurrentBg());

    // WCAG AA readability checks in dark mode.
    QVERIFY(contrastRatio(theme::text(), theme::surface()) >= 12.0);
    QVERIFY(contrastRatio(theme::muted(), theme::surface()) >= 4.5);
    QVERIFY(contrastRatio(theme::accent(), theme::surface()) >= 4.5);
    QVERIFY(contrastRatio(theme::selectionText(), theme::selectionBg()) >= 4.5);
    QVERIFY(contrastRatio(theme::text(), theme::hit()) >= 4.5);
    QVERIFY(contrastRatio(theme::searchCurrentText(), theme::searchCurrentBg()) >= 4.5);
    QVERIFY(contrastRatio(theme::danger(), theme::dangerBg()) >= 4.5);
    QVERIFY(contrastRatio(theme::dangerText(), theme::dangerBg()) >= 4.5);
  }

  // faint used as text (hints, placeholders, captions) meets WCAG AA on every
  // surface it is drawn on, hover fills and dark popovers included.
  void faintTextMeetsContrastInBothThemes() {
    auto over = [](const QColor& top, const QColor& under) {
      const qreal a = top.alphaF();
      return QColor::fromRgbF(top.redF() * a + under.redF() * (1 - a), top.greenF() * a + under.greenF() * (1 - a),
                              top.blueF() * a + under.blueF() * (1 - a));
    };
    for (const auto scheme : {Qt::ColorScheme::Light, Qt::ColorScheme::Dark}) {
      setScheme(scheme);
      for (const QColor& back : {theme::bg(), theme::surface(), theme::raised(), theme::popover(),
                                 over(theme::hover(), theme::bg()), over(theme::hover(), theme::raised())})
        QVERIFY2(contrastRatio(theme::faintText(), back) >= 4.5,
                 qPrintable(theme::faintText().name() + " on " + back.name()));
      QCOMPARE(theme::appPalette().color(QPalette::PlaceholderText), theme::faintText());
    }
  }

  // Project rule: no focus rings or focus borders; focus may show only as
  // the hover fill.
  void dialogFieldsShowNoFocusBorder() {
    for (const auto scheme : {Qt::ColorScheme::Light, Qt::ColorScheme::Dark}) {
      setScheme(scheme);
      const QString css = theme::dialogControlsCss();
      static const QRegularExpression focusRule(QStringLiteral("(QLineEdit|QComboBox)[^{}]*:focus[^{}]*\\{([^}]*)\\}"));
      auto rules = focusRule.globalMatch(css);
      int count = 0;
      while (rules.hasNext()) {
        const auto rule = rules.next();
        ++count;
        QVERIFY2(!rule.captured(2).contains(QStringLiteral("border")), qPrintable(rule.captured(0)));
        QVERIFY2(!rule.captured(2).contains(QStringLiteral("outline: 1")), qPrintable(rule.captured(0)));
      }
      QVERIFY(count > 0);
    }
  }

  void primaryFillGreysOutWhileTheWindowIsInactive() {
    // CDS window-inactive desaturation: primary fills go gray-450 / gray-400.
    setScheme(Qt::ColorScheme::Light);
    QCOMPARE(theme::primaryFill(), theme::text());
    QCOMPARE(theme::primaryFillHover(), theme::primaryHover());
    qApp->setProperty("velloraTestWindowInactive", true);
    QCOMPARE(theme::primaryFill(), QColor("#7b7974"));
    QCOMPARE(theme::primaryFillHover(), QColor("#898781"));
    QVERIFY(theme::primaryFillCss(QStringLiteral("QPushButton")).contains(QStringLiteral("#7b7974")));
    qApp->setProperty("velloraTestWindowInactive", QVariant());
    QCOMPARE(theme::primaryFill(), theme::text());
  }

  void hairlinesAreOneDevicePixel() {
    QCOMPARE(theme::hairlineWidth(1.0), 1.0);
    QCOMPARE(theme::hairlineWidth(2.0), 0.5);
    QCOMPARE(theme::hairlineWidth(1.25), 0.8);
  }

  // A table grid in a see-through colour is one shape: each line one device
  // row or column on whole device pixels, and where a row line crosses a
  // column line the pixel is no darker than the lines (stroking each line
  // covered every crossing twice).
  void tableGridCrossingsAreCoveredOnce() {
    const QColor ink(0, 0, 0, 60);
    const QList<QLineF> grid{QLineF(0, 20, 120, 20), QLineF(0, 53, 120, 53),
                             QLineF(30, 0, 30, 80), QLineF(71, 0, 71, 80)};
    for (const qreal ratio : {1.0, 1.25, 1.5, 2.0})
      for (const qreal shift : {0.0, 0.5, 1.0}) {
        QImage image((QSizeF(122, 82) * ratio).toSize(), QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(ratio);
        image.fill(Qt::white);
        {
          QPainter painter(&image);
          painter.setRenderHint(QPainter::Antialiasing, true);
          painter.translate(shift, shift);
          painter.setPen(Qt::NoPen);
          painter.setBrush(ink);
          painter.drawPath(theme::hairlineGridPath(painter, grid));
        }
        const QString at = QStringLiteral("x%1 shift %2").arg(ratio).arg(shift);
        QSet<int> greys;
        for (int y = 0; y < image.height(); ++y)
          for (int x = 0; x < image.width(); ++x)
            if (qGray(image.pixel(x, y)) != 255) greys.insert(qGray(image.pixel(x, y)));
        // One shade only: no half-tone edge, no darker crossing.
        QVERIFY2(greys.size() == 1, qPrintable(at + QStringLiteral(": %1 shades").arg(greys.size())));
        // Down a column clear of the column lines: one device row per row line.
        int rows = 0;
        const int column = int((shift + 10) * ratio);
        for (int y = 0; y < image.height(); ++y) rows += qGray(image.pixel(column, y)) != 255;
        QVERIFY2(rows == 2, qPrintable(at + QStringLiteral(": %1 device rows for two lines").arg(rows)));
        int columns = 0;
        const int row = int((shift + 10) * ratio);
        for (int x = 0; x < image.width(); ++x) columns += qGray(image.pixel(x, row)) != 255;
        QVERIFY2(columns == 2, qPrintable(at + QStringLiteral(": %1 device columns for two lines").arg(columns)));
      }
  }

  void darkColdStartRendersChromeAndViews() {
    setScheme(Qt::ColorScheme::Dark);
    const QString markdown = QStringLiteral(
        "# Dark Heading\n\n"
        "Body paragraph with `code` and [link](https://example.com) and ![missing](nope.png).\n\n"
        "> Quoted text with [quoted link](https://example.com).\n\n"
        "```ts\nconst answer = 42;\n```\n");
    const QString path = fixture(markdown.toUtf8(), QStringLiteral("dark-cold.md"));

    MainWindow window;
    window.resize(960, 760);
    window.show();
    window.openPath(path);
    QTRY_VERIFY_WITH_TIMEOUT(!window.isAsyncBusy(), 5000);
    QCoreApplication::processEvents();

    auto* doc = window.findChild<DocumentView*>(QStringLiteral("documentView"));
    auto* toolbar = window.findChild<Toolbar*>();
    QVERIFY(doc);
    QVERIFY(toolbar);

    const QImage docImage = doc->viewport()->grab().toImage();
    QVERIFY(countColour(docImage, theme::surface()) > 5000);
    QVERIFY(countColour(docImage, theme::codeBg()) > 200);
    QVERIFY2(countNearColour(docImage, theme::accent()) > 20, accentCounts(docImage).constData());
    // The missing image's chip. Its dark fill needs no font at all. Its label
    // is checked against the same label drawn here in the same font and
    // colour, so the check holds whatever fonts the machine has: Windows
    // runs the suites on the offscreen platform, whose FreeType database may
    // not load the system fonts ("FT_New_Face failed"), and then draws few or
    // no glyph pixels in exactly the danger colour.
    QVERIFY2(countColour(docImage, theme::dangerBg()) > 60,
             QByteArray::number(countColour(docImage, theme::dangerBg())).constData());
    QImage label(320, 40, QImage::Format_RGB32);
    label.fill(theme::dangerBg());
    {
      QPainter painter(&label);
      painter.setFont(theme::bodyFont(13));
      painter.setPen(theme::danger());
      painter.drawText(label.rect().adjusted(8, 4, -8, -4), Qt::AlignVCenter | Qt::TextSingleLine,
                       QStringLiteral("图片缺失：nope.png"));
    }
    const int labelExact = countColour(label, theme::danger());
    const int labelNear = countNearColour(label, theme::danger(), 60);
    const QByteArray dangerCounts = QStringLiteral("document: %1 exact, %2 near; label alone: %3 exact, %4 near")
                                        .arg(countColour(docImage, theme::danger()))
                                        .arg(countNearColour(docImage, theme::danger(), 60))
                                        .arg(labelExact).arg(labelNear).toUtf8();
    QVERIFY2(countColour(docImage, theme::danger()) >= qMin(10, labelExact / 2), dangerCounts.constData());
    QVERIFY2(countNearColour(docImage, theme::danger(), 60) >= labelNear / 2, dangerCounts.constData());

    const QImage toolbarImage = toolbar->grab().toImage();
    QVERIFY(countColour(toolbarImage, theme::bg()) > 1000);

    // Search panel and outline panel follow dark raised/bg surfaces.
    window.openSearchPanel(false);
    auto* search = window.findChild<SearchPanel*>();
    QVERIFY(search && search->isVisible());
    // The panel fades in (200 ms); grab() draws through that effect, so a
    // grab before the last frame blends the surface with what is behind it.
    // A slow machine (the macOS runner) can still be mid-fade after a fixed
    // wait, so wait for the entrance itself to finish.
    auto* entrance = search->graphicsEffect()
                         ? search->graphicsEffect()->findChild<QVariantAnimation*>("surfaceEnterAnimation")
                         : nullptr;
    QVERIFY(entrance);
    QTRY_VERIFY_WITH_TIMEOUT(entrance->state() == QAbstractAnimation::Stopped, 5000);
    QCoreApplication::processEvents();
    const QImage searchImage = search->grab().toImage();
    QVERIFY(countColour(searchImage, theme::raised()) > 500);
  }

  void liveThemeSwitchUpdatesDocumentWithoutDirtyingOrClearingUndo() {
    setScheme(Qt::ColorScheme::Light);
    const QString original = QStringLiteral(
        "# Live Switch\n\n"
        "Editable paragraph with [Open documentation link](https://example.com).\n\n"
        "> Quote line\n\n"
        "```ts\nconst item = 1;\n```\n");
    const QString path = fixture(original.toUtf8(), QStringLiteral("live-switch.md"));

    DocumentView view;
    view.resize(820, 700);
    view.show();
    view.setPlan(bridge::planFor(original).value("plan").toObject(), path);
    QCoreApplication::processEvents();

    // Perform an edit so both pendingEdits and undo stack are populated.
    QVERIFY(view.revealText(QStringLiteral("Editable")));
    view.setFocus();
    QTest::keyClicks(&view, QStringLiteral("Edited"));
    QCoreApplication::processEvents();
    QVERIFY(view.hasPendingEdits());
    QVERIFY(view.document()->isUndoAvailable());
    const auto editsBefore = view.pendingEdits();
    const QString plainBefore = view.document()->toPlainText();

    const QImage lightImage = view.viewport()->grab().toImage();
    QVERIFY(countColour(lightImage, QColor("#fcfcfb")) > 5000);

    // Switch Light -> Dark while editing.
    setScheme(Qt::ColorScheme::Dark);
    const QImage darkImage = view.viewport()->grab().toImage();
    QVERIFY(countColour(darkImage, QColor("#151515")) > 5000);
    QCOMPARE(countColour(darkImage, QColor("#fcfcfb")), 0);
    QVERIFY(countColour(darkImage, theme::codeBg()) > 200);
    QVERIFY2(countNearColour(darkImage, theme::accent()) > 15, accentCounts(darkImage).constData());
    QCOMPARE(view.palette().color(QPalette::Text), theme::text());
    QCOMPARE(view.palette().color(QPalette::Highlight), theme::selectionBg());
    bool foundDarkLinkFormat = false;
    for (QTextBlock b = view.document()->begin(); b.isValid(); b = b.next()) {
      for (const auto& range : b.layout()->formats()) {
        if (range.format.foreground().color() == theme::accent()) {
          foundDarkLinkFormat = true;
          break;
        }
      }
    }
    QVERIFY(foundDarkLinkFormat);

    // Document state and undo history must be completely untouched.
    QCOMPARE(view.document()->toPlainText(), plainBefore);
    QCOMPARE(view.pendingEdits(), editsBefore);
    QVERIFY(view.document()->isUndoAvailable());

    // Switch Dark -> Light and verify undo still reverts the user's edit cleanly.
    setScheme(Qt::ColorScheme::Light);
    const QImage backLightImage = view.viewport()->grab().toImage();
    QVERIFY(countColour(backLightImage, QColor("#fcfcfb")) > 5000);
    QCOMPARE(view.pendingEdits(), editsBefore);

    QTest::keyClick(&view, Qt::Key_Z, Qt::ControlModifier);
    QCoreApplication::processEvents();
    QVERIFY(!view.hasPendingEdits());
  }

  void liveThemeSwitchUpdatesSourceSearchAndModalDialog() {
    setScheme(Qt::ColorScheme::Light);
    const QString content = QStringLiteral("alpha beta alpha\n");
    const QString path = fixture(content.toUtf8(), QStringLiteral("source-switch.md"));

    MainWindow window;
    window.resize(820, 640);
    window.show();
    window.openPath(path, true);
    QTRY_VERIFY_WITH_TIMEOUT(!window.isAsyncBusy(), 5000);
    QCoreApplication::processEvents();

    auto* source = window.findChild<SourceView*>(QStringLiteral("sourceView"));
    QVERIFY(source && source->isVisible());
    window.openSearchPanel(false);
    auto* search = window.findChild<SearchPanel*>();
    auto* query = search->findChild<QLineEdit*>();
    QVERIFY(query);
    query->setText(QStringLiteral("alpha"));
    QCoreApplication::processEvents();

    QVERIFY(countColour(source->viewport()->grab().toImage(), QColor("#9a4f35")) > 30);
    QVERIFY(countColour(source->viewport()->grab().toImage(), QColor("#f3e6bd")) > 30);

    // Live switch to Dark updates SourceView background and search ExtraSelections.
    setScheme(Qt::ColorScheme::Dark);
    const QImage darkSource = source->viewport()->grab().toImage();
    QVERIFY(countColour(darkSource, QColor("#151515")) > 2000);
    QVERIFY(countColour(darkSource, QColor("#a84f32")) > 30);
    QVERIFY(countColour(darkSource, QColor("#594a21")) > 30);

    // ModalDialog updates its raised background immediately on colorSchemeChanged.
    ModalDialog dialog(&window, QStringLiteral("标题"), QStringLiteral("内容"),
                       QStringLiteral("确认"), QStringLiteral("取消"));
    dialog.setGraphicsEffect(nullptr);
    dialog.show();
    QCoreApplication::processEvents();
    const QImage darkModal = dialog.grab().toImage();
    const qreal dpr = darkModal.devicePixelRatio();
    QCOMPARE(darkModal.pixelColor(qRound(12 * dpr), qRound(40 * dpr)), QColor("#1a1a19"));

    setScheme(Qt::ColorScheme::Light);
    const QImage lightModal = dialog.grab().toImage();
    QCOMPARE(lightModal.pixelColor(qRound(12 * dpr), qRound(40 * dpr)), QColor("#ffffff"));
  }

  void readingTextKeepsDesignedOutlinesAcrossThemes() {
    if (theme::legacyTextRendering()) QSKIP("VELLORA_TEXT_RENDERING=legacy keeps the old rendering");
    // Reading text from 14 px keeps the designed outline; interface text and
    // smaller reading text keep the default hinting.
    QCOMPARE(theme::bodyFont(16).hintingPreference(), QFont::PreferNoHinting);
    QCOMPARE(theme::bodyFont(14, QFont::DemiBold).hintingPreference(), QFont::PreferNoHinting);
    QCOMPARE(theme::monoFont(14).hintingPreference(), QFont::PreferNoHinting);
    QCOMPARE(theme::bodyFont(13).hintingPreference(), QFont::PreferDefaultHinting);
    QCOMPARE(theme::monoFont(13).hintingPreference(), QFont::PreferDefaultHinting);
    QCOMPARE(theme::uiFont(16).hintingPreference(), QFont::PreferDefaultHinting);
    QCOMPARE(theme::uiFont(13).hintingPreference(), QFont::PreferDefaultHinting);

    setScheme(Qt::ColorScheme::Light);
    const QString original = QStringLiteral(
        "# Rendering\n\nBody **bold** and `code` text.\n\n| A | B |\n| --- | --- |\n| cell | value |\n\n"
        "```ts\nconst item = 1;\n```\n");
    const QString path = fixture(original.toUtf8(), QStringLiteral("text-rendering.md"));
    DocumentView view;
    view.resize(820, 700);
    view.show();
    view.setPlan(bridge::planFor(original).value("plan").toObject(), path);
    QCoreApplication::processEvents();
    QCOMPARE(view.document()->defaultFont().hintingPreference(), QFont::PreferNoHinting);
    // Every text fragment of 14 px or more is reading text, code included.
    const auto readingFragmentsUnhinted = [&] {
      int checked = 0;
      for (QTextBlock block = view.document()->begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
          const QFont font = it.fragment().charFormat().font();
          if (font.pixelSize() < 14) continue;
          if (font.hintingPreference() != QFont::PreferNoHinting) return false;
          ++checked;
        }
      }
      return checked > 3;
    };
    QVERIFY(readingFragmentsUnhinted());
    SourceView source;
    QCOMPARE(source.font().hintingPreference(), QFont::PreferNoHinting);

    // A theme switch changes colours only.
    setScheme(Qt::ColorScheme::Dark);
    QVERIFY(readingFragmentsUnhinted());
    QCOMPARE(source.font().hintingPreference(), QFont::PreferNoHinting);
    setScheme(Qt::ColorScheme::Light);
    QVERIFY(readingFragmentsUnhinted());
  }
};

QTEST_MAIN(ThemeRegressions)
#include "theme_regressions.moc"
