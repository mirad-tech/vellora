# Production and test libraries share these source groups. Keep main, the
# test-hook-dependent units, the display driver and math in their own targets.
DOCVIEW_UNITS = bridge code_highlight document_view document_accessibility \
                image_transfer share_card remote_images
DOCVIEW_PARTS = document_view_build document_view_edit document_view_export \
                document_view_math document_view_serialize document_view_wiki
APP_UNITS = app_settings chrome anchored_popup document_stats export file_tree_panel \
            revisions main_window tab_strip settings_page source_view ui_language \
            update_check wiki_index wiki_ui whats_new
APP_PARTS = main_window_sidebar main_window_tabs main_window_wiki revision_diff

DOCVIEW_HEADERS = $$PWD/src/document_view_internal.h $$PWD/src/image_decode.h $$PWD/src/theme.h
APP_HEADERS = $$PWD/src/ui_text.h
win32: APP_HEADERS += $$PWD/src/windows_path.h
DOCVIEW_SOURCES =
APP_SOURCES =
for(unit, DOCVIEW_UNITS) {
    DOCVIEW_SOURCES += $$PWD/src/$${unit}.cpp
    DOCVIEW_HEADERS += $$PWD/src/$${unit}.h
}
for(unit, DOCVIEW_PARTS): DOCVIEW_SOURCES += $$PWD/src/$${unit}.cpp
for(unit, APP_UNITS) {
    APP_SOURCES += $$PWD/src/$${unit}.cpp
    APP_HEADERS += $$PWD/src/$${unit}.h
}
for(unit, APP_PARTS): APP_SOURCES += $$PWD/src/$${unit}.cpp

COMMON_SOURCES = $$DOCVIEW_SOURCES $$APP_SOURCES $$PWD/src/display_animation_driver.cpp
COMMON_HEADERS = $$DOCVIEW_HEADERS $$APP_HEADERS $$PWD/src/display_animation_driver.h \
                 $$PWD/src/app_style.h $$PWD/src/hairline.h $$PWD/src/heap_trim.h \
                 $$PWD/src/motion.h $$PWD/src/shortcuts.h $$PWD/src/single_instance.h $$PWD/src/spring.h
