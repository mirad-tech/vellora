include($$PWD/test_docview.pri)
DEFINES += VELLORA_TEST_HAS_APP
QT += concurrent
SOURCES += \
    $$PWD/../src/app_settings.cpp \
    $$PWD/../src/app_update.cpp \
    $$PWD/../src/chrome.cpp \
    $$PWD/../src/export.cpp \
    $$PWD/../src/file_tree_panel.cpp \
    $$PWD/../src/main_window.cpp \
    $$PWD/../src/settings_page.cpp \
    $$PWD/../src/source_view.cpp \
    $$PWD/../src/ui_language.cpp \
    $$PWD/../src/update_check.cpp
HEADERS += \
    $$PWD/../src/app_settings.h \
    $$PWD/../src/app_update.h \
    $$PWD/../src/chrome.h \
    $$PWD/../src/export.h \
    $$PWD/../src/heading_anchor.h \
    $$PWD/../src/file_tree_panel.h \
    $$PWD/../src/main_window.h \
    $$PWD/../src/settings_page.h \
    $$PWD/../src/source_view.h \
    $$PWD/../src/ui_language.h \
    $$PWD/../src/ui_text.h \
    $$PWD/../src/update_check.h
