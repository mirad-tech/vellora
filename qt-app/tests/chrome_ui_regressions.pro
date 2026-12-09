include($$PWD/test_common.pri)
QT += svg
TARGET = vellora-chrome-ui-regressions
DEFINES += VELLORA_CHROME_UI_TEST_HOOKS
SOURCES += chrome_ui_regressions.cpp $$PWD/../src/chrome.cpp
HEADERS += $$PWD/../src/chrome.h $$PWD/../src/theme.h
win32: LIBS += -luser32
