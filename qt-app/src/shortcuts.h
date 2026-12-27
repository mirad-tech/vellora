// Customisable keyboard shortcuts (Settings > Shortcuts).
//
// Every shortcut Vellora handles itself is an Action with one or more default
// key combinations. The user may replace an action's combination or clear it;
// only the changes are stored (app_settings::Preferences::shortcuts, by the
// action's stable id), so a reset is removing them. MainWindow publishes the
// current changes with setOverrides(); the views ask matches() instead of
// comparing keys themselves.
//
// Editing keys owned by the text widgets (undo, redo, copy, cut, paste, select
// all), Esc and Alt are fixed: they are listed but never rebound or taken.
#pragma once

#include <QKeyCombination>
#include <QKeyEvent>
#include <QKeySequence>
#include <QList>
#include <QMap>
#include <QString>

#include "ui_text.h"

namespace shortcuts {

enum class Action {
  Open, Save, Export, Settings, ToggleMode, ToggleSidebar, RevealFile, Backlinks,
  Find, Replace,
  Bold, Italic, InlineCode, Strike, Math, Quote, CodeBlock, OrderedList, BulletList,
  Paragraph, Heading1, Heading2, Heading3, Heading4, Heading5, Heading6,
  Rename, Delete,
  NextTab, PreviousTab, CloseTab, ReopenTab, Back, Forward,
  Count
};

enum class Group { FileAndWindow, Find, Format, Files, Tabs };

inline constexpr int kActionCount = static_cast<int>(Action::Count);

inline Action actionAt(int index) { return static_cast<Action>(index); }

struct ActionSpec {
  const char* id;
  Group group;
  QString (*name)();
  QKeyCombination primary;
  QKeyCombination secondary = {};
};

inline const ActionSpec& spec(Action action) {
  constexpr auto ctrl = Qt::ControlModifier;
  constexpr auto shift = Qt::ShiftModifier;
  constexpr auto alt = Qt::AltModifier;
  static const ActionSpec kSpecs[kActionCount] = {
      {"open", Group::FileAndWindow, [] { return ui::tr("打开文件"); }, ctrl | Qt::Key_O},
      {"save", Group::FileAndWindow, [] { return ui::tr("保存"); }, ctrl | Qt::Key_S},
      {"export", Group::FileAndWindow, [] { return ui::tr("导出为 HTML、PDF 或 PNG"); }, (ctrl | shift) | Qt::Key_E},
      {"settings", Group::FileAndWindow, [] { return ui::tr("打开设置"); }, ctrl | Qt::Key_Comma},
      {"toggleMode", Group::FileAndWindow, [] { return ui::tr("切换文档 / 源码"); }, QKeyCombination(Qt::Key_F6)},
      {"toggleSidebar", Group::FileAndWindow, [] { return ui::tr("显示或隐藏侧边栏"); }, ctrl | Qt::Key_Backslash},
      {"revealFile", Group::FileAndWindow, [] { return ui::tr("在侧边栏显示文件"); }, (ctrl | shift) | Qt::Key_R},
      // Ctrl+Shift+B is the quote format below.
      {"backlinks", Group::FileAndWindow, [] { return ui::tr("查看反向链接"); }, (ctrl | shift) | Qt::Key_L},
      {"find", Group::Find, [] { return ui::tr("查找"); }, ctrl | Qt::Key_F},
      {"replace", Group::Find, [] { return ui::tr("替换"); }, ctrl | Qt::Key_H},
      {"bold", Group::Format, [] { return ui::tr("粗体"); }, ctrl | Qt::Key_B},
      {"italic", Group::Format, [] { return ui::tr("斜体"); }, ctrl | Qt::Key_I},
      {"inlineCode", Group::Format, [] { return ui::tr("行内代码"); }, ctrl | Qt::Key_E},
      {"strike", Group::Format, [] { return ui::tr("删除线"); }, (ctrl | shift) | Qt::Key_X, (ctrl | shift) | Qt::Key_S},
      {"math", Group::Format, [] { return ui::tr("公式"); }, (ctrl | shift) | Qt::Key_M},
      {"quote", Group::Format, [] { return ui::tr("引用"); }, (ctrl | shift) | Qt::Key_B},
      {"codeBlock", Group::Format, [] { return ui::tr("代码块"); }, (ctrl | alt) | Qt::Key_C},
      {"orderedList", Group::Format, [] { return ui::tr("有序列表"); }, (ctrl | shift) | Qt::Key_7},
      {"bulletList", Group::Format, [] { return ui::tr("无序列表"); }, (ctrl | shift) | Qt::Key_8},
      {"paragraph", Group::Format, [] { return ui::tr("正文"); }, (ctrl | alt) | Qt::Key_0},
      {"heading1", Group::Format, [] { return ui::tr("一级标题"); }, (ctrl | alt) | Qt::Key_1},
      {"heading2", Group::Format, [] { return ui::tr("二级标题"); }, (ctrl | alt) | Qt::Key_2},
      {"heading3", Group::Format, [] { return ui::tr("三级标题"); }, (ctrl | alt) | Qt::Key_3},
      {"heading4", Group::Format, [] { return ui::tr("四级标题"); }, (ctrl | alt) | Qt::Key_4},
      {"heading5", Group::Format, [] { return ui::tr("五级标题"); }, (ctrl | alt) | Qt::Key_5},
      {"heading6", Group::Format, [] { return ui::tr("六级标题"); }, (ctrl | alt) | Qt::Key_6},
      {"rename", Group::Files, [] { return ui::tr("重命名"); }, QKeyCombination(Qt::Key_F2)},
      {"delete", Group::Files, [] { return ui::tr("删除"); }, QKeyCombination(Qt::Key_Delete)},
      {"nextTab", Group::Tabs, [] { return ui::tr("下一个标签"); }, ctrl | Qt::Key_Tab, ctrl | Qt::Key_PageDown},
      {"previousTab", Group::Tabs, [] { return ui::tr("上一个标签"); }, (ctrl | shift) | Qt::Key_Tab, ctrl | Qt::Key_PageUp},
      {"closeTab", Group::Tabs, [] { return ui::tr("关闭标签"); }, ctrl | Qt::Key_W},
      {"reopenTab", Group::Tabs, [] { return ui::tr("重新打开关闭的标签"); }, (ctrl | shift) | Qt::Key_T},
#ifdef Q_OS_MACOS
      // Option+Left/Right move the caret by word on macOS: Cmd+[ and Cmd+]
      // go back and forward instead, as in Finder and Safari.
      {"back", Group::Tabs, [] { return ui::tr("后退"); }, ctrl | Qt::Key_BracketLeft},
      {"forward", Group::Tabs, [] { return ui::tr("前进"); }, ctrl | Qt::Key_BracketRight},
#else
      {"back", Group::Tabs, [] { return ui::tr("后退"); }, alt | Qt::Key_Left},
      {"forward", Group::Tabs, [] { return ui::tr("前进"); }, alt | Qt::Key_Right},
#endif
  };
  return kSpecs[static_cast<int>(action)];
}

// Stable id, used as the settings key. Never translated or renamed.
inline QString id(Action action) { return QString::fromLatin1(spec(action).id); }
inline Group group(Action action) { return spec(action).group; }
inline QString name(Action action) { return action < Action::Count ? spec(action).name() : QString(); }

inline QString groupName(Group group) {
  switch (group) {
    case Group::FileAndWindow: return ui::tr("文件与窗口");
    case Group::Find: return ui::tr("查找");
    case Group::Format: return ui::tr("文本格式");
    case Group::Files: return ui::tr("侧边栏文件");
    case Group::Tabs: return ui::tr("标签页");
  }
  return QString();
}

// No key at all. (A default QKeyCombination holds Qt::Key_unknown.)
inline bool isEmpty(QKeyCombination combination) {
  return combination.key() == Qt::Key_unknown || combination.toCombined() == 0;
}

inline QList<QKeyCombination> defaults(Action action) {
  if (action >= Action::Count) return {};
  const auto& s = spec(action);
  return isEmpty(s.secondary) ? QList<QKeyCombination>{s.primary} : QList<QKeyCombination>{s.primary, s.secondary};
}

// A key combination as stored and shown: "Ctrl+Shift+E", empty for none.
inline QString toText(QKeyCombination combination) {
  if (isEmpty(combination)) return QString();
  return QKeySequence(combination).toString(QKeySequence::PortableText);
}

inline QKeyCombination fromText(const QString& text) {
  const QKeySequence sequence = QKeySequence::fromString(text, QKeySequence::PortableText);
  return sequence.isEmpty() ? QKeyCombination() : sequence[0];
}

// The combination a key press stands for, the same on every keyboard layout:
// with Shift held, US-layout symbols over the digit row read as the digit
// (Ctrl+Shift+7 arrives as Ctrl+Shift+& on some systems). Keypad and lone
// modifiers are ignored.
inline QKeyCombination normalized(const QKeyEvent* event) {
  int key = event->key();
  const Qt::KeyboardModifiers modifiers =
      event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier);
  if (key == Qt::Key_Control || key == Qt::Key_Shift || key == Qt::Key_Alt || key == Qt::Key_Meta ||
      key == Qt::Key_AltGr || key == 0 || key == Qt::Key_unknown)
    return QKeyCombination();
  if (modifiers & Qt::ShiftModifier) {
    constexpr char kShiftedDigits[] = ")!@#$%^&*(";
    for (int i = 0; i < 10; ++i) {
      if (key == static_cast<unsigned char>(kShiftedDigits[i])) {
        key = Qt::Key_0 + i;
        break;
      }
    }
  }
  if (key == Qt::Key_Backtab) key = Qt::Key_Tab;
  return QKeyCombination(modifiers, static_cast<Qt::Key>(key));
}

// True while the settings page records a new shortcut: the window then lets
// every key through to it instead of acting on it.
inline bool& recording() {
  static bool active = false;
  return active;
}

// The user's changes: action id -> combination text ("" = no shortcut).
inline QMap<QString, QString>& overrideStore() {
  static QMap<QString, QString> store;
  return store;
}

inline void setOverrides(const QMap<QString, QString>& overrides) { overrideStore() = overrides; }

inline QList<QKeyCombination> bindings(Action action, const QMap<QString, QString>& overrides) {
  const auto it = overrides.constFind(id(action));
  if (it == overrides.constEnd()) return defaults(action);
  const QKeyCombination combination = fromText(*it);
  if (isEmpty(combination)) return {};
  return {combination};
}

inline QList<QKeyCombination> bindings(Action action) { return bindings(action, overrideStore()); }

// For tooltips and menus: the first combination, empty when none.
inline QKeySequence sequence(Action action) {
  const QList<QKeyCombination> list = bindings(action);
  return list.isEmpty() ? QKeySequence() : QKeySequence(list.first());
}

inline bool matches(Action action, const QKeyEvent* event) {
  const QKeyCombination pressed = normalized(event);
  return !isEmpty(pressed) && bindings(action).contains(pressed);
}

// True when any action (including user overrides) is bound to `combination`.
inline bool isBound(QKeyCombination combination) {
  if (isEmpty(combination)) return false;
  for (int i = 0; i < kActionCount; ++i) {
    if (bindings(actionAt(i)).contains(combination)) return true;
  }
  return false;
}

// The first of `candidates` the key press is bound to, or Action::Count.
inline Action matchAny(const QKeyEvent* event, std::initializer_list<Action> candidates) {
  const QKeyCombination pressed = normalized(event);
  if (isEmpty(pressed)) return Action::Count;
  for (Action action : candidates) {
    if (bindings(action).contains(pressed)) return action;
  }
  return Action::Count;
}

// Keys that belong to text editing and the window: listed, never taken.
struct FixedKey {
  QString name;
  QString keys;
  QList<QKeyCombination> combinations;
};

inline QList<FixedKey> fixedKeys() {
  const auto ctrl = Qt::ControlModifier;
  return {
      {ui::tr("撤销"), QStringLiteral("Ctrl+Z"), {ctrl | Qt::Key_Z}},
      {ui::tr("重做"), QStringLiteral("Ctrl+Y"), {ctrl | Qt::Key_Y, (ctrl | Qt::ShiftModifier) | Qt::Key_Z}},
      {ui::tr("复制 / 剪切 / 粘贴"), QStringLiteral("Ctrl+C / X / V"),
       {ctrl | Qt::Key_C, ctrl | Qt::Key_X, ctrl | Qt::Key_V}},
      {ui::tr("全选"), QStringLiteral("Ctrl+A"), {ctrl | Qt::Key_A}},
      {ui::tr("关闭面板或取消"), QStringLiteral("Esc"), {QKeyCombination(Qt::Key_Escape)}},
      {ui::tr("显示顶部栏"), QStringLiteral("Alt"), {}},
  };
}

// Whether a combination may be bound at all: it needs Ctrl, Alt or Meta, or
// is a function key, Delete or Insert, so plain typing is never taken.
inline bool assignable(QKeyCombination combination) {
  if (isEmpty(combination) || combination.key() == Qt::Key_Escape) return false;
  const Qt::Key key = combination.key();
  return (combination.keyboardModifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) ||
         (key >= Qt::Key_F1 && key <= Qt::Key_F35) || key == Qt::Key_Delete || key == Qt::Key_Insert;
}

}  // namespace shortcuts
