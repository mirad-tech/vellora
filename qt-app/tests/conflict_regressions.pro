VELLORA_TEST_LIB = app
include($$PWD/test_app.pri)
TARGET = vellora-conflict-regressions
SOURCES += conflict_regressions.cpp
HEADERS += $$PWD/../src/single_instance.h
