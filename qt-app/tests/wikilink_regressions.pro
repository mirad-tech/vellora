VELLORA_TEST_LIB = app
include($$PWD/test_app.pri)
# The motion override (velloraTestSurfaceMotion) for cards that animate in.
TARGET = vellora-wikilink-regressions
SOURCES += wikilink_regressions.cpp
