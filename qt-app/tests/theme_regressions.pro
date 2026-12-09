include($$PWD/test_app.pri)
TARGET = vellora-theme-regressions
DEFINES += VELLORA_THEME_TEST_HOOKS
SOURCES += theme_regressions.cpp
