include($$PWD/test_app.pri)
TARGET = vellora-conflict-regressions
DEFINES += VELLORA_CONFLICT_TEST_HOOKS
SOURCES += conflict_regressions.cpp
HEADERS += $$PWD/../src/single_instance.h
