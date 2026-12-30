include($$PWD/test_docview.pri)
DEFINES += VELLORA_TEST_HAS_APP
QT += concurrent
# With VELLORA_TEST_LIB = app these come from tests/test_lib_app.pro (see test_docview.pri).
isEmpty(VELLORA_TEST_LIB) {
    SOURCES += \
        $$PWD/../src/app_settings.cpp \
        $$PWD/../src/app_update.cpp \
        $$PWD/../src/chrome.cpp \
        $$PWD/../src/document_stats.cpp \
        $$PWD/../src/export.cpp \
        $$PWD/../src/file_tree_panel.cpp \
        $$PWD/../src/revisions.cpp \
        $$PWD/../src/main_window.cpp \
        $$PWD/../src/main_window_settings.cpp \
        $$PWD/../src/main_window_sidebar.cpp \
        $$PWD/../src/main_window_wiki.cpp \
        $$PWD/../src/main_window_tabs.cpp \
        $$PWD/../src/tab_strip.cpp \
        $$PWD/../src/settings_page.cpp \
        $$PWD/../src/source_view.cpp \
        $$PWD/../src/ui_language.cpp \
        $$PWD/../src/update_check.cpp \
        $$PWD/../src/wiki_index.cpp \
        $$PWD/../src/wiki_ui.cpp \
        $$PWD/../src/whats_new.cpp
    HEADERS += \
        $$PWD/../src/app_settings.h \
        $$PWD/../src/app_update.h \
        $$PWD/../src/chrome.h \
        $$PWD/../src/document_stats.h \
        $$PWD/../src/export.h \
        $$PWD/../src/file_tree_panel.h \
        $$PWD/../src/revisions.h \
        $$PWD/../src/main_window.h \
        $$PWD/../src/settings_page.h \
        $$PWD/../src/source_view.h \
        $$PWD/../src/tab_strip.h \
        $$PWD/../src/ui_language.h \
        $$PWD/../src/ui_text.h \
        $$PWD/../src/update_check.h \
        $$PWD/../src/wiki_index.h \
        $$PWD/../src/wiki_ui.h \
        $$PWD/../src/whats_new.h
}
