include($$PWD/test_app.pri)
# The motion override (velloraTestSurfaceMotion) for cards that animate in.
DEFINES += VELLORA_CHROME_UI_TEST_HOOKS
TARGET = vellora-wikilink-regressions
SOURCES += wikilink_regressions.cpp
