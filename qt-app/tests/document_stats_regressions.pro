VELLORA_TEST_LIB = app
include($$PWD/test_app.pri)
TARGET = vellora-document-stats-regressions
SOURCES += document_stats_regressions.cpp
TRANSLATIONS += $$PWD/../translations/vellora_en.ts
CONFIG += lrelease embed_translations
