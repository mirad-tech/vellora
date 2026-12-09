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
  qreal tagWidth = 0;  // `\tag{...}`, drawn apart from the body; 0 when untagged
  qreal tagGap = 0;    // least space between the body and its tag
  QString error;     // set when !ok: why the formula could not be drawn
};

// Unicode Greek letters become their commands; empty when the formula is
// rejected before layout (too long, too deep, or defines commands).
QString normalized(const QString& tex, QString* error = nullptr);

Metrics measure(const QString& tex, bool display, qreal pixelSize);

// Body plus tag, as drawn when the tag directly follows the body.
inline qreal fullWidth(const Metrics& metrics) {
  return metrics.tagWidth > 0 ? metrics.width + metrics.tagGap + metrics.tagWidth : metrics.width;
}

// `origin` is the left end of the baseline. The tag, if any, is drawn with its
// left edge at `tagX` (same coordinates as `origin`), or right after the body
// when `tagX` is negative.
void paint(QPainter* painter, const QPointF& origin, const QString& tex, bool display, qreal pixelSize,
           const QColor& color, qreal tagX = -1);

// Formulas larger than this are not drawn (an error is shown instead).
constexpr qreal kMaxExtent = 4096;

}  // namespace math_render
