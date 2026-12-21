include($$PWD/test_common.pri)
QT += svg
TARGET = vellora-chrome-ui-regressions
DEFINES += VELLORA_CHROME_UI_TEST_HOOKS
SOURCES += chrome_ui_regressions.cpp $$PWD/../src/chrome.cpp $$PWD/../src/display_animation_driver.cpp
HEADERS += $$PWD/../src/chrome.h $$PWD/../src/theme.h $$PWD/../src/display_animation_driver.h
win32: LIBS += -luser32 -ldxgi -ldwmapi
