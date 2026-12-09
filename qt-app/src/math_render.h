#pragma once

#include <QColor>
#include <QPointF>
#include <QSizeF>
#include <QString>

class QPainter;

// LaTeX math for `$...$` and `$$...$$`, drawn natively by MicroTeX (no web
// engine). GUI thread only. Layouts are cached by formula, style and size.
namespace math_render {

struct Metrics {
  bool ok = false;
  qreal width = 0;
  qreal ascent = 0;  // above the baseline
  qreal depth = 0;   // below the baseline
  QString error;     // set when !ok: why the formula could not be drawn
};

// Unicode Greek letters become their commands; empty when the formula is
// rejected before layout (too long, too deep, or defines commands).
QString normalized(const QString& tex, QString* error = nullptr);

Metrics measure(const QString& tex, bool display, qreal pixelSize);

// `origin` is the left end of the baseline.
void paint(QPainter* painter, const QPointF& origin, const QString& tex, bool display, qreal pixelSize,
           const QColor& color);

// Formulas larger than this are not drawn (an error is shown instead).
constexpr qreal kMaxExtent = 4096;

}  // namespace math_render
