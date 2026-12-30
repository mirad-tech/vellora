# Shared production sources compiled once and linked by both app and test-app
# when VELLORA_APP_COMMON_LIB=1 is passed (build.sh --test / build.ps1 -Test).
# Only files completely independent of VELLORA_ENABLE_TEST_HOOKS belong here
# (main.cpp, app_update.cpp, and main_window_settings.cpp stay in vellora.pro).
QT += core gui widgets svg network concurrent
linux: qtHaveModule(gui-private): QT += gui-private
CONFIG += staticlib c++17
CONFIG -= debug_and_release
TEMPLATE = lib
TARGET = vellora-app-common

DEFINES += NOMINMAX WIN32_LEAN_AND_MEAN
INCLUDEPATH += $$PWD/src

# MicroTeX headers only (linking and resources stay on vellora.pro).
MICROTEX_SRC = $$clean_path($$PWD/../third_party/microtex)
INCLUDEPATH += $$MICROTEX_SRC/src

SOURCES += \
    $$PWD/src/app_settings.cpp \
    $$PWD/src/bridge.cpp \
    $$PWD/src/chrome.cpp \
    $$PWD/src/code_highlight.cpp \
    $$PWD/src/display_animation_driver.cpp \
    $$PWD/src/document_accessibility.cpp \
    $$PWD/src/document_stats.cpp \
    $$PWD/src/document_view.cpp \
    $$PWD/src/document_view_build.cpp \
    $$PWD/src/document_view_edit.cpp \
    $$PWD/src/document_view_export.cpp \
    $$PWD/src/document_view_math.cpp \
    $$PWD/src/document_view_serialize.cpp \
    $$PWD/src/document_view_wiki.cpp \
    $$PWD/src/export.cpp \
    $$PWD/src/file_tree_panel.cpp \
    $$PWD/src/image_transfer.cpp \
    $$PWD/src/revisions.cpp \
    $$PWD/src/share_card.cpp \
    $$PWD/src/main_window.cpp \
    $$PWD/src/main_window_sidebar.cpp \
    $$PWD/src/main_window_tabs.cpp \
    $$PWD/src/main_window_wiki.cpp \
    $$PWD/src/math_render.cpp \
    $$PWD/src/remote_images.cpp \
    $$PWD/src/settings_page.cpp \
    $$PWD/src/source_view.cpp \
    $$PWD/src/tab_strip.cpp \
    $$PWD/src/ui_language.cpp \
    $$PWD/src/update_check.cpp \
    $$PWD/src/whats_new.cpp \
    $$PWD/src/wiki_index.cpp \
    $$PWD/src/wiki_ui.cpp

HEADERS += \
    $$PWD/src/app_settings.h \
    $$PWD/src/app_style.h \
    $$PWD/src/bridge.h \
    $$PWD/src/chrome.h \
    $$PWD/src/code_highlight.h \
    $$PWD/src/display_animation_driver.h \
    $$PWD/src/document_accessibility.h \
    $$PWD/src/document_stats.h \
    $$PWD/src/document_view.h \
    $$PWD/src/document_view_internal.h \
    $$PWD/src/export.h \
    $$PWD/src/file_tree_panel.h \
    $$PWD/src/hairline.h \
    $$PWD/src/heap_trim.h \
    $$PWD/src/image_decode.h \
    $$PWD/src/image_transfer.h \
    $$PWD/src/revisions.h \
    $$PWD/src/share_card.h \
    $$PWD/src/main_window.h \
    $$PWD/src/math_render.h \
    $$PWD/src/motion.h \
    $$PWD/src/remote_images.h \
    $$PWD/src/settings_page.h \
    $$PWD/src/shortcuts.h \
    $$PWD/src/single_instance.h \
    $$PWD/src/source_view.h \
    $$PWD/src/spring.h \
    $$PWD/src/tab_strip.h \
    $$PWD/src/theme.h \
    $$PWD/src/ui_language.h \
    $$PWD/src/ui_text.h \
    $$PWD/src/update_check.h \
    $$PWD/src/whats_new.h \
    $$PWD/src/wiki_index.h \
    $$PWD/src/wiki_ui.h
