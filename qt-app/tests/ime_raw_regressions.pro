include($$PWD/test_app.pri)
TARGET = vellora-ime-raw-regressions
DEFINES += VELLORA_REMOTE_IMAGE_TEST_HOOKS
SOURCES += ime_raw_regressions.cpp
