VELLORA_TEST_LIB = app
include($$PWD/test_app.pri)
# The drag tests register a running QDrag (see dropAt in the suite).
QT += gui-private
CONFIG += no_private_qt_headers_warning
TARGET = vellora-ime-raw-regressions
SOURCES += ime_raw_regressions.cpp
