#pragma once

#include <QPainter>
#include <QProxyStyle>
#include <QStyleFactory>
#include <QStyleOption>
#include <QWidget>

#include "motion.h"
#include "theme.h"

// The application style: Fusion, minus every keyboard focus outline. Vellora
// draws no focus ring anywhere (buttons, check boxes, lists, line edits);
// keyboard focus itself is unchanged and still reaches accessibility.
// Fusion on every platform, so nothing of the look comes from the native style.
class AppStyle final : public QProxyStyle {
 public:
  AppStyle() : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))) {}

  using QProxyStyle::polish;
  void polish(QWidget* widget) override {
    QProxyStyle::polish(widget);
    if (!widget) return;
    // macOS draws its own focus ring round some widgets; never here either.
    widget->setAttribute(Qt::WA_MacShowFocusRect, false);
    // Tooltips and pop-ups carry no system drop shadow (Windows and macOS add
    // one otherwise): only cards have a shadow, and it is self-drawn. Polish
    // runs before the window exists, so the flag reaches its creation.
    const Qt::WindowType type = widget->windowType();
    if (widget->isWindow() && (type == Qt::ToolTip || type == Qt::Popup) && !widget->testAttribute(Qt::WA_WState_Created))
      widget->overrideWindowFlags(widget->windowFlags() | Qt::NoDropShadowWindowHint);
    // Tooltips are the menu card too: round, see-through corners, no native
    // border (PE_PanelTipLabel below paints the card).
    if (widget->isWindow() && type == Qt::ToolTip && widget->inherits("QTipLabel")) styleTooltip(widget);
    // Every menu is the app's menu card, Qt's own ones (text field context
    // menus) included; the app's menus are styled already and skip this.
    if (auto* menu = qobject_cast<QMenu*>(widget)) styleMenu(menu);
  }

  void drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* painter,
                     const QWidget* widget = nullptr) const override {
    if (element == PE_FrameFocusRect) return;
    if ((element == PE_IndicatorCheckBox || element == PE_IndicatorItemViewItemCheck) && option && painter) {
      // List items and standalone boxes share the same outer edge in all three states.
      painter->save();
      painter->setRenderHint(QPainter::Antialiasing);
      const QRectF box(option->rect);
      const qreal scale = qMin(box.width(), box.height()) / 14.0;
      const bool enabled = option->state & State_Enabled;
      if (!(option->state & (State_On | State_NoChange))) {
        const QColor border = (option->state & State_MouseOver) ? theme::muted() : theme::faint();
        painter->setPen(QPen(enabled ? border : theme::disabled(), 1.0));
        painter->setBrush(enabled ? theme::raised() : theme::surface());
        painter->drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), 2.5 * scale, 2.5 * scale);
        painter->restore();
        return;
      }
      painter->setPen(Qt::NoPen);
      painter->setBrush(enabled ? theme::text() : theme::disabled());
      painter->drawRoundedRect(box, 3.0 * scale, 3.0 * scale);
      painter->translate(box.center());
      painter->scale(scale, scale);
      painter->setPen(QPen(theme::raised(), 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
      if (option->state & State_NoChange) {
        painter->drawLine(QPointF(-3.5, 0.0), QPointF(3.5, 0.0));
      } else {
        const QPointF tick[] = {{-3.5, 0}, {-1, 2.5}, {3.5, -2.5}};
        painter->drawPolyline(tick, 3);
      }
      painter->restore();
      return;
    }
    if (element == PE_PanelTipLabel && option && painter) {
      // A tooltip: the menu card, theme::menuRadius() round with a hairline,
      // no shadow. A window that cannot be see-through is filled whole and
      // cut to shape by its mask (styleTooltip).
      const bool opaque = !widget || !widget->testAttribute(Qt::WA_TranslucentBackground);
      motion_detail::paintMenuCard(*painter, QRectF(option->rect), opaque);
      return;
    }
    const Unfocused unfocused(option);
    QProxyStyle::drawPrimitive(element, option, painter, widget);
  }

  int pixelMetric(PixelMetric metric, const QStyleOption* option = nullptr,
                  const QWidget* widget = nullptr) const override {
    // Room inside a tooltip's card, clear of its rounded corners (QTipLabel's
    // margin is one more than this).
    if (metric == PM_ToolTipLabelFrameWidth) return 4;
    return QProxyStyle::pixelMetric(metric, option, widget);
  }

  void drawControl(ControlElement element, const QStyleOption* option, QPainter* painter,
                   const QWidget* widget = nullptr) const override {
    const Unfocused unfocused(option);
    QProxyStyle::drawControl(element, option, painter, widget);
  }

  void drawComplexControl(ComplexControl control, const QStyleOptionComplex* option, QPainter* painter,
                          const QWidget* widget = nullptr) const override {
    const Unfocused unfocused(option);
    QProxyStyle::drawComplexControl(control, option, painter, widget);
  }

 private:
  // Clears State_HasFocus on the caller's option for one draw call, whatever
  // its subclass, and puts it back afterwards.
  class Unfocused {
   public:
    explicit Unfocused(const QStyleOption* option) : option_(const_cast<QStyleOption*>(option)) {
      if (option_) {
        saved_ = option_->state;
        option_->state &= ~QStyle::State_HasFocus;
      }
    }
    ~Unfocused() {
      if (option_) option_->state = saved_;
    }
    Unfocused(const Unfocused&) = delete;
    Unfocused& operator=(const Unfocused&) = delete;

   private:
    QStyleOption* option_;
    QStyle::State saved_;
  };
};
