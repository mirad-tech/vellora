VELLORA_TEST_LIB = app
include($$PWD/test_app.pri)
TARGET = vellora-i18n-regressions
SOURCES += i18n_regressions.cpp
TRANSLATIONS += $$PWD/../translations/vellora_en.ts
CONFIG += lrelease embed_translations
