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

SOURCES += \
    src/main.cpp \
    src/bridge.cpp \
    src/code_highlight.cpp \
    src/chrome.cpp \
    src/display_animation_driver.cpp \
    src/document_view.cpp \
    src/document_view_build.cpp \
    src/document_view_edit.cpp \
    src/document_view_export.cpp \
    src/document_view_math.cpp \
    src/document_view_serialize.cpp \
    src/document_view_wiki.cpp \
    src/main_window.cpp \
    src/main_window_settings.cpp \
    src/main_window_sidebar.cpp \
    src/main_window_wiki.cpp \
    src/source_view.cpp

HEADERS += \
    src/app_style.h \
    src/bridge.h \
    src/code_highlight.h \
    src/chrome.h \
    src/display_animation_driver.h \
    src/hairline.h \
    src/motion.h \
    src/spring.h \
    src/document_view.h \
    src/document_view_internal.h \
    src/main_window.h \
    src/single_instance.h \
    src/source_view.h \
    src/theme.h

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
VERSION = 0.6.1
QMAKE_TARGET_PRODUCT = "Vellora"
QMAKE_TARGET_DESCRIPTION = "Vellora"
QMAKE_TARGET_COMPANY = "Vellora Contributors"

RESOURCES += $$PWD/resources.qrc

SOURCES += $$PWD/src/document_accessibility.cpp
HEADERS += $$PWD/src/document_accessibility.h

# display_animation_driver.cpp waits for the vertical blank.
win32: LIBS += -ldxgi -ldwmapi

win32-msvc* {
    QMAKE_LFLAGS += /MANIFESTINPUT:$$shell_quote($$shell_path($$PWD/windows.manifest))
    PRE_TARGETDEPS += $$quote($$PWD/windows.manifest)
}

HEADERS += $$PWD/src/image_decode.h
HEADERS += $$PWD/src/heap_trim.h

SOURCES += $$PWD/src/file_tree_panel.cpp
HEADERS += $$PWD/src/file_tree_panel.h
SOURCES += $$PWD/src/main_window_tabs.cpp $$PWD/src/tab_strip.cpp
HEADERS += $$PWD/src/tab_strip.h

# Wiki links: the folder index, `[[` completion and the backlinks card.
SOURCES += $$PWD/src/wiki_index.cpp $$PWD/src/wiki_ui.cpp
HEADERS += $$PWD/src/wiki_index.h $$PWD/src/wiki_ui.h

SOURCES += $$PWD/src/app_settings.cpp
HEADERS += $$PWD/src/app_settings.h $$PWD/src/shortcuts.h

# Settings page and the opt-in update check (QtNetwork, above).
SOURCES += $$PWD/src/settings_page.cpp $$PWD/src/update_check.cpp
HEADERS += $$PWD/src/settings_page.h $$PWD/src/update_check.h

# "What's new" card after an update; the notes per release are in whats-new/*.json.
SOURCES += $$PWD/src/whats_new.cpp
HEADERS += $$PWD/src/whats_new.h

# UI language: Simplified Chinese source text, English from translations/.
# lrelease compiles the .ts and embed_translations puts the .qm in the
# resources under :/i18n, so nothing ships beside the executable.
SOURCES += $$PWD/src/ui_language.cpp
HEADERS += $$PWD/src/ui_language.h $$PWD/src/ui_text.h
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

# Network images (off unless the user turns them on).
SOURCES += $$PWD/src/remote_images.cpp
HEADERS += $$PWD/src/remote_images.h

# In-app update (download, verify, install on restart).
SOURCES += $$PWD/src/app_update.cpp
HEADERS += $$PWD/src/app_update.h

# Export as HTML and PDF (QPdfWriter and page layouts from Qt GUI).
# Nothing of it is created before the user exports.
SOURCES += $$PWD/src/export.cpp
HEADERS += $$PWD/src/export.h
