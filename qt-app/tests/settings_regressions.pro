VELLORA_TEST_LIB = app
include($$PWD/test_app.pri)
TARGET = vellora-settings-regressions
SOURCES += settings_regressions.cpp
TRANSLATIONS += $$PWD/../translations/vellora_en.ts
CONFIG += lrelease embed_translations
