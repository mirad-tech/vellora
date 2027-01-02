include($$PWD/test_docview.pri)
DEFINES += VELLORA_TEST_HAS_APP
QT += concurrent
# With VELLORA_TEST_LIB = app these come from tests/test_lib_app.pro (see test_docview.pri).
isEmpty(VELLORA_TEST_LIB) {
    SOURCES += $$APP_SOURCES $$PWD/../src/app_update.cpp $$PWD/../src/main_window_settings.cpp
    HEADERS += $$APP_HEADERS $$PWD/../src/app_update.h
}
