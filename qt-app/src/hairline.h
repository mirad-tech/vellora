// Hairlines and the card shadow on widgets that are styled by a style sheet.
// A style sheet border is whole logical pixels (two device pixels at 200 %),
// so those widgets keep a 1px transparent border for its room and get the
// hairline painted on top here: one device pixel on every platform.
#pragma once

#include <QEvent>
#include <QList>
#include <QPainter>
#include <QPointer>
#include <QVariant>
#include <QWidget>
#include <utility>

#include "theme.h"

namespace hairline {

namespace detail {

// Paints the hairline right after the widget's own painting.
class Painter final : public QObject {
 public:
  explicit Painter(QWidget* widget) : QObject(widget) { widget->installEventFilter(this); }
  int sides = theme::HairlineAll;
  qreal radius = 0;
  bool strong = false;

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (event->type() != QEvent::Paint || busy_) return QObject::eventFilter(watched, event);
    auto* widget = static_cast<QWidget*>(watched);
    busy_ = true;
    watched->event(event);  // the widget's own painting first
    busy_ = false;
    if (sides != 0) {
      QPainter painter(widget);
      theme::paintHairline(painter, QRectF(widget->rect()), sides, radius,
                           strong ? theme::borderStrong() : theme::border());
    }
    return true;
  }

 private:
  bool busy_ = false;
};

// Paints the card shadow under every visible card registered with it, after
// the host's own background and before its children. The host is an
// ancestor with room round the cards, so the shadow is not clipped.
class Shadows final : public QObject {
 public:
  explicit Shadows(QWidget* host) : QObject(host), host_(host) { host->installEventFilter(this); }
  void add(QWidget* card) {
    if (!cards_.contains(card)) cards_.append(card);
  }

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (watched != host_ || event->type() != QEvent::Paint || busy_) return QObject::eventFilter(watched, event);
    busy_ = true;
    watched->event(event);
    busy_ = false;
    QPainter painter(host_);
    cards_.removeAll(QPointer<QWidget>());
    for (const QPointer<QWidget>& card : std::as_const(cards_)) {
      if (!card || !card->isVisibleTo(host_) || !host_->isAncestorOf(card)) continue;
      const QRectF rect(QPointF(card->mapTo(host_, QPoint(0, 0))), QSizeF(card->size()));
      theme::paintCardShadow(painter, rect, card->property("velloraCardShadow").toReal());
    }
    return true;
  }

 private:
  QWidget* host_;
  QList<QPointer<QWidget>> cards_;
  bool busy_ = false;
};

inline Painter* painterOf(QWidget* widget) {
  return dynamic_cast<Painter*>(widget->property("velloraHairline").value<QObject*>());
}

}  // namespace detail

// Gives `widget` a hairline on `sides` (theme::HairlineSide flags), round
// `radius` when it has all four. Calling it again updates it; sides 0 hides it.
inline void set(QWidget* widget, int sides, qreal radius = 0, bool strong = false) {
  if (!widget) return;
  detail::Painter* painter = detail::painterOf(widget);
  if (!painter) {
    if (sides == 0) return;
    painter = new detail::Painter(widget);
    widget->setProperty("velloraHairline", QVariant::fromValue<QObject*>(painter));
  }
  if (painter->sides == sides && painter->radius == radius && painter->strong == strong) return;
  painter->sides = sides;
  painter->radius = radius;
  painter->strong = strong;
  widget->update();
}

// Marks `card` as a card: `host` (its parent unless given, an ancestor with
// room round it) paints the card shadow under it.
inline void setCardShadow(QWidget* card, qreal radius, QWidget* host = nullptr) {
  if (!card) return;
  if (!host) host = card->parentWidget();
  if (!host) return;
  card->setProperty("velloraCardShadow", radius);
  auto* shadows = dynamic_cast<detail::Shadows*>(host->property("velloraCardShadows").value<QObject*>());
  if (!shadows) {
    shadows = new detail::Shadows(host);
    host->setProperty("velloraCardShadows", QVariant::fromValue<QObject*>(shadows));
  }
  shadows->add(card);
  host->update();
}

}  // namespace hairline
