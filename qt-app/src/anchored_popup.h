#pragma once

#include <QFrame>
#include <QPointer>
#include <QVector>

class QScrollArea;
namespace motion {
class SpringAnimation;
}

// A toolbar popup follows its anchor and closes when the anchor disappears.
class AnchoredPopup : public QWidget {
  Q_OBJECT
 public:
  void dismiss();
  void reposition();
  QWidget* card() const { return card_; }
  QRect cardGeometry() const { return QRect(mapToGlobal(card_->pos()), card_->size()); }
  // Consume a click on the anchor so its release cannot reopen the popup.
  bool takeClosedByAnchorPress();

 signals:
  void visibilityChanged(bool visible);

 protected:
  AnchoredPopup(QWidget* parent, const QString& prefix, int preferredWidth, int leftInset = 0);
  void showAt(QWidget* anchor);
  void applyCardTheme(const QString& extraCss = {});
  virtual int cardHeight(int width, int room) = 0;
  virtual void afterPositioned() {}
  void hideEvent(QHideEvent* event) override;
  bool eventFilter(QObject* watched, QEvent* event) override;

  static constexpr int kCardBorder = 1;
  QFrame* card_;
  QScrollArea* scroll_;

 private:
  void mousePressEvent(QMouseEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void showEvent(QShowEvent* event) override;
  void updateMask();

  const int preferredWidth_;
  QPointer<QWidget> anchor_;
  QVector<QPointer<QWidget>> watched_;
  qint64 anchorPressAt_ = -1;
  motion::SpringAnimation* entrance_;
  QPoint placed_;
  int entranceLift_ = 0;
};
