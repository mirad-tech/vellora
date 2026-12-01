#pragma once

#include <QProxyStyle>
#include <QStyleFactory>
#include <QStyleOption>

// The application style: Fusion, minus every keyboard focus outline. Vellora
// draws no focus ring anywhere (buttons, check boxes, lists, line edits);
// keyboard focus itself is unchanged and still reaches accessibility.
class AppStyle final : public QProxyStyle {
 public:
  AppStyle() : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))) {}

  void drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* painter,
                     const QWidget* widget = nullptr) const override {
    if (element == PE_FrameFocusRect) return;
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
