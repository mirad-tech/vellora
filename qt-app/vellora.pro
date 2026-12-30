QT += core gui widgets svg network concurrent
# Linux: asks the xcb platform whether a compositor runs (wiki_ui.cpp), so
# popups with rounded corners are masked instead of drawn on black.
linux: qtHaveModule(gui-private): QT += gui-private
CONFIG += c++17
CONFIG -= debug_and_release
TEMPLATE = app
TARGET = vellora

DEFINES += NOMINMAX WIN32_LEAN_AND_MEAN

INCLUDEPATH += $$PWD/src

# Only these three translation units check VELLORA_ENABLE_TEST_HOOKS.
SOURCES += \
    src/main.cpp \
    src/app_update.cpp \
    src/main_window_settings.cpp

HEADERS += \
    src/app_update.h

# When VELLORA_APP_COMMON_LIB=1 is set (multi-target --test builds), link the
# shared production static library built once by vellora_common.pro instead of
# compiling the other 29 .cpp files twice for app and test-app.
!isEmpty(VELLORA_APP_COMMON_LIB) {
    VELLORA_APP_COMMON_DIR = $$clean_path($$OUT_PWD/../app-common)
    win32 {
        VELLORA_APP_COMMON_FILE = $$VELLORA_APP_COMMON_DIR/vellora-app-common.lib
    } else {
        VELLORA_APP_COMMON_FILE = $$VELLORA_APP_COMMON_DIR/libvellora-app-common.a
    }
    LIBS += $$quote($$VELLORA_APP_COMMON_FILE)
    PRE_TARGETDEPS += $$quote($$VELLORA_APP_COMMON_FILE)
    VELLORA_MATH_LINK_ONLY = 1
} else {
    SOURCES += \
        src/app_settings.cpp \
        src/bridge.cpp \
        src/chrome.cpp \
        src/code_highlight.cpp \
        src/display_animation_driver.cpp \
        src/document_accessibility.cpp \
        src/document_stats.cpp \
        src/document_view.cpp \
        src/document_view_build.cpp \
        src/document_view_edit.cpp \
        src/document_view_export.cpp \
        src/document_view_math.cpp \
        src/document_view_serialize.cpp \
        src/document_view_wiki.cpp \
        src/export.cpp \
        src/file_tree_panel.cpp \
        src/image_transfer.cpp \
        src/revisions.cpp \
        src/share_card.cpp \
        src/main_window.cpp \
        src/main_window_sidebar.cpp \
        src/main_window_tabs.cpp \
        src/main_window_wiki.cpp \
        src/remote_images.cpp \
        src/settings_page.cpp \
        src/source_view.cpp \
        src/tab_strip.cpp \
        src/ui_language.cpp \
        src/update_check.cpp \
        src/whats_new.cpp \
        src/wiki_index.cpp \
        src/wiki_ui.cpp

    HEADERS += \
        src/app_settings.h \
        src/app_style.h \
        src/bridge.h \
        src/chrome.h \
        src/code_highlight.h \
        src/display_animation_driver.h \
        src/document_accessibility.h \
        src/document_stats.h \
        src/document_view.h \
        src/document_view_internal.h \
        src/export.h \
        src/file_tree_panel.h \
        src/hairline.h \
        src/heap_trim.h \
        src/image_decode.h \
        src/image_transfer.h \
        src/revisions.h \
        src/share_card.h \
        src/main_window.h \
        src/motion.h \
        src/remote_images.h \
        src/settings_page.h \
        src/shortcuts.h \
        src/single_instance.h \
        src/source_view.h \
        src/spring.h \
        src/tab_strip.h \
        src/theme.h \
        src/ui_language.h \
        src/ui_text.h \
        src/update_check.h \
        src/whats_new.h \
        src/wiki_index.h \
        src/wiki_ui.h
}

# Rust core + markdown engine, linked as a static library.
include($$PWD/bridge.pri)
include($$PWD/math.pri)

RC_ICONS = $$PWD/../installer/assets/vellora.ico
# macOS: Vellora.app with its icon, version and the Markdown document types
# Finder offers it for (Open With, or set as the default app for .md).
macx {
    TARGET = Vellora
    ICON = $$PWD/../installer/macos/vellora.icns
    QMAKE_INFO_PLIST = $$PWD/../installer/macos/Info.plist
    QMAKE_TARGET_BUNDLE_PREFIX = io.github.mirad-tech
}
VERSION = 0.6.2
QMAKE_TARGET_PRODUCT = "Vellora"
QMAKE_TARGET_DESCRIPTION = "Vellora"
QMAKE_TARGET_COMPANY = "Vellora Contributors"

RESOURCES += $$PWD/resources.qrc

# display_animation_driver.cpp waits for the vertical blank.
win32: LIBS += -ldxgi -ldwmapi

win32-msvc* {
    QMAKE_LFLAGS += /MANIFESTINPUT:$$shell_quote($$shell_path($$PWD/windows.manifest))
    PRE_TARGETDEPS += $$quote($$PWD/windows.manifest)
}

# UI language: Simplified Chinese source text, English from translations/.
# lrelease compiles the .ts and embed_translations puts the .qm in the
# resources under :/i18n, so nothing ships beside the executable.
TRANSLATIONS += $$PWD/translations/vellora_en.ts $$PWD/translations/qt_extra_zh_CN.ts
CONFIG += lrelease embed_translations
# Qt's own strings (the text-field context menu: Undo, Cut, Paste...) in
# Chinese, embedded too so neither installer has to ship translations/. A Qt
# without its translations still builds: ui_language.cpp then keeps Qt's own
# menus in English, so a missing catalogue is a warning, not an error.
QT_ZH_QM = $$[QT_INSTALL_TRANSLATIONS]/qtbase_zh_CN.qm
exists($$QT_ZH_QM) {
    qt_zh_translations.files = $$QT_ZH_QM
    qt_zh_translations.base = $$[QT_INSTALL_TRANSLATIONS]
    qt_zh_translations.prefix = /i18n
    RESOURCES += qt_zh_translations
} else {
    warning("Missing $$QT_ZH_QM; Qt's own menus (the text-field context menu) stay English.")
}

# Linux / BSD: `make install` (honours INSTALL_ROOT) lays out the binary,
# desktop entry, MIME glob and hicolor icons under PREFIX (default /usr/local).
unix:!macx {
    isEmpty(PREFIX): PREFIX = /usr/local
    target.path = $$PREFIX/bin
    desktop.files = $$PWD/../installer/linux/vellora.desktop
    desktop.path = $$PREFIX/share/applications
    mime.files = $$PWD/../installer/linux/vellora-markdown.xml
    mime.path = $$PREFIX/share/mime/packages
    for(size, $$list(16 24 32 48 64 256)) {
        icon_$${size}.path = $$PREFIX/share/icons/hicolor/$${size}x$${size}/apps
        icon_$${size}.extra = mkdir -p $$shell_quote($(INSTALL_ROOT)$$PREFIX/share/icons/hicolor/$${size}x$${size}/apps) && $$QMAKE_COPY $$shell_quote($$PWD/../installer/linux/icons/vellora-$${size}.png) $$shell_quote($(INSTALL_ROOT)$$PREFIX/share/icons/hicolor/$${size}x$${size}/apps/vellora.png)
        # Installed under the theme name "vellora" by the copy above.
        INSTALLS += icon_$${size}
    }
    INSTALLS += target desktop mime
}
