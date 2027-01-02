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

include($$PWD/sources.pri)
SOURCES += $$COMMON_SOURCES $$PWD/src/math_render.cpp
HEADERS += $$COMMON_HEADERS $$PWD/src/math_render.h
