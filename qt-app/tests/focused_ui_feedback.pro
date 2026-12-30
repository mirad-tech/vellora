include($$PWD/test_common.pri)
QT += svg
TARGET = vellora-focused-ui-feedback
DEFINES += VELLORA_CHROME_UI_TEST_HOOKS VELLORA_THEME_TEST_HOOKS
SOURCES += focused_ui_feedback.cpp $$PWD/../src/chrome.cpp $$PWD/../src/source_view.cpp $$PWD/../src/share_card.cpp
HEADERS += $$PWD/../src/chrome.h $$PWD/../src/source_view.h $$PWD/../src/theme.h $$PWD/../src/share_card.h
win32: LIBS += -luser32
