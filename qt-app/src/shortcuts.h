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

#include <QHash>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QKeySequence>
#include <QList>
#include <QMap>
#include <QString>

#include "ui_text.h"

namespace shortcuts {

enum class Action {
  Open, Save, Settings, ToggleMode, ToggleSidebar, RevealFile,
  Find, Replace,
  Bold, Italic, InlineCode, Strike, Quote, CodeBlock, OrderedList, BulletList,
  Paragraph, Heading1, Heading2, Heading3, Heading4, Heading5, Heading6,
  Rename, Delete,
  Count
};

enum class Group { FileAndWindow, Find, Format, Files };

inline constexpr int kActionCount = static_cast<int>(Action::Count);

inline Action actionAt(int index) { return static_cast<Action>(index); }

// Stable id, used as the settings key. Never translated or renamed.
inline QString id(Action action) {
  static const char* const ids[kActionCount] = {
      "open", "save", "settings", "toggleMode", "toggleSidebar", "revealFile",
      "find", "replace",
      "bold", "italic", "inlineCode", "strike", "quote", "codeBlock", "orderedList", "bulletList",
      "paragraph", "heading1", "heading2", "heading3", "heading4", "heading5", "heading6",
      "rename", "delete"};
  return QString::fromLatin1(ids[static_cast<int>(action)]);
}

inline Group group(Action action) {
  switch (action) {
    case Action::Open: case Action::Save: case Action::Settings: case Action::ToggleMode:
    case Action::ToggleSidebar: case Action::RevealFile:
      return Group::FileAndWindow;
    case Action::Find: case Action::Replace: return Group::Find;
    case Action::Rename: case Action::Delete: return Group::Files;
    default: return Group::Format;
  }
}

inline QString groupName(Group group) {
  switch (group) {
    case Group::FileAndWindow: return ui::tr("文件与窗口");
    case Group::Find: return ui::tr("查找");
    case Group::Format: return ui::tr("文本格式");
    case Group::Files: return ui::tr("侧边栏文件");
  }
  return QString();
}

inline QString name(Action action) {
  switch (action) {
    case Action::Open: return ui::tr("打开文件");
    case Action::Save: return ui::tr("保存");
    case Action::Settings: return ui::tr("打开设置");
    case Action::ToggleMode: return ui::tr("切换文档 / 源码");
    case Action::ToggleSidebar: return ui::tr("显示或隐藏侧边栏");
    case Action::RevealFile: return ui::tr("在侧边栏显示文件");
    case Action::Find: return ui::tr("查找");
    case Action::Replace: return ui::tr("替换");
    case Action::Bold: return ui::tr("粗体");
    case Action::Italic: return ui::tr("斜体");
    case Action::InlineCode: return ui::tr("行内代码");
    case Action::Strike: return ui::tr("删除线");
    case Action::Quote: return ui::tr("引用");
    case Action::CodeBlock: return ui::tr("代码块");
    case Action::OrderedList: return ui::tr("有序列表");
    case Action::BulletList: return ui::tr("无序列表");
    case Action::Paragraph: return ui::tr("正文");
    case Action::Heading1: return ui::tr("一级标题");
    case Action::Heading2: return ui::tr("二级标题");
    case Action::Heading3: return ui::tr("三级标题");
    case Action::Heading4: return ui::tr("四级标题");
    case Action::Heading5: return ui::tr("五级标题");
    case Action::Heading6: return ui::tr("六级标题");
    case Action::Rename: return ui::tr("重命名");
    case Action::Delete: return ui::tr("删除");
    case Action::Count: break;
  }
  return QString();
}

inline QList<QKeyCombination> defaults(Action action) {
  const auto ctrl = Qt::ControlModifier;
  const auto shift = Qt::ShiftModifier;
  const auto alt = Qt::AltModifier;
  switch (action) {
    case Action::Open: return {ctrl | Qt::Key_O};
    case Action::Save: return {ctrl | Qt::Key_S};
    case Action::Settings: return {ctrl | Qt::Key_Comma};
    case Action::ToggleMode: return {QKeyCombination(Qt::Key_F6)};
    case Action::ToggleSidebar: return {ctrl | Qt::Key_Backslash};
    case Action::RevealFile: return {(ctrl | shift) | Qt::Key_E};
    case Action::Find: return {ctrl | Qt::Key_F};
    case Action::Replace: return {ctrl | Qt::Key_H};
    case Action::Bold: return {ctrl | Qt::Key_B};
    case Action::Italic: return {ctrl | Qt::Key_I};
    case Action::InlineCode: return {ctrl | Qt::Key_E};
    // Two defaults: Ctrl+Shift+X and the older Ctrl+Shift+S.
    case Action::Strike: return {(ctrl | shift) | Qt::Key_X, (ctrl | shift) | Qt::Key_S};
    case Action::Quote: return {(ctrl | shift) | Qt::Key_B};
    case Action::CodeBlock: return {(ctrl | alt) | Qt::Key_C};
    case Action::OrderedList: return {(ctrl | shift) | Qt::Key_7};
    case Action::BulletList: return {(ctrl | shift) | Qt::Key_8};
    case Action::Paragraph: return {(ctrl | alt) | Qt::Key_0};
    case Action::Heading1: return {(ctrl | alt) | Qt::Key_1};
    case Action::Heading2: return {(ctrl | alt) | Qt::Key_2};
    case Action::Heading3: return {(ctrl | alt) | Qt::Key_3};
    case Action::Heading4: return {(ctrl | alt) | Qt::Key_4};
    case Action::Heading5: return {(ctrl | alt) | Qt::Key_5};
    case Action::Heading6: return {(ctrl | alt) | Qt::Key_6};
    case Action::Rename: return {QKeyCombination(Qt::Key_F2)};
    case Action::Delete: return {QKeyCombination(Qt::Key_Delete)};
    case Action::Count: break;
  }
  return {};
}

// No key at all. (A default QKeyCombination holds Qt::Key_unknown.)
inline bool isEmpty(QKeyCombination combination) {
  return combination.key() == Qt::Key_unknown || combination.toCombined() == 0;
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
    static const QHash<int, int> digits{
        {Qt::Key_Exclam, Qt::Key_1}, {Qt::Key_At, Qt::Key_2}, {Qt::Key_NumberSign, Qt::Key_3},
        {Qt::Key_Dollar, Qt::Key_4}, {Qt::Key_Percent, Qt::Key_5}, {Qt::Key_AsciiCircum, Qt::Key_6},
        {Qt::Key_Ampersand, Qt::Key_7}, {Qt::Key_Asterisk, Qt::Key_8}, {Qt::Key_ParenLeft, Qt::Key_9},
        {Qt::Key_ParenRight, Qt::Key_0}};
    key = digits.value(key, key);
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
  if (isEmpty(pressed)) return false;
  for (const QKeyCombination& combination : bindings(action)) {
    if (combination == pressed) return true;
  }
  return false;
}

// The first of `candidates` the key press is bound to, or Action::Count.
inline Action matchAny(const QKeyEvent* event, std::initializer_list<Action> candidates) {
  for (Action action : candidates) {
    if (matches(action, event)) return action;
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
  if (isEmpty(combination)) return false;
  const Qt::Key key = combination.key();
  if (key == Qt::Key_Escape || key == Qt::Key_Tab || key == Qt::Key_Return || key == Qt::Key_Enter ||
      key == Qt::Key_Backspace)
    return combination.keyboardModifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier) &&
           key != Qt::Key_Escape;
  if (combination.keyboardModifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))
    return true;
  return (key >= Qt::Key_F1 && key <= Qt::Key_F35) || key == Qt::Key_Delete || key == Qt::Key_Insert;
}

}  // namespace shortcuts
