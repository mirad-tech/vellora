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
    // Every menu is the app's menu card, Qt's own ones (text field context
    // menus) included; the app's menus are styled already and skip this.
    if (auto* menu = qobject_cast<QMenu*>(widget)) styleMenu(menu);
  }

  void drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* painter,
                     const QWidget* widget = nullptr) const override {
    if (element == PE_FrameFocusRect) return;
    if (element == PE_PanelTipLabel && option && painter) {
      // A tooltip: the popover surface with a hairline, square, no shadow.
      painter->fillRect(option->rect, theme::popover());
      theme::paintHairline(*painter, QRectF(option->rect), theme::HairlineAll, 0, theme::borderStrong());
      return;
    }
    const Unfocused unfocused(option);
    QProxyStyle::drawPrimitive(element, option, painter, widget);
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
