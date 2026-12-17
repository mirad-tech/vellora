QT += core gui widgets testlib
CONFIG += c++17 testcase console
CONFIG -= debug_and_release app_bundle
TEMPLATE = app
DEFINES += NOMINMAX WIN32_LEAN_AND_MEAN
# Test-only opt-in hooks (no-ops unless a test sets the hook/property). Defining
# them uniformly across all test targets keeps header layouts identical so every
# app/docview suite can link the prebuilt VELLORA_TEST_LIB static library.
# Production binaries (vellora.pro) do not include test_common.pri.
DEFINES += VELLORA_CHROME_UI_TEST_HOOKS VELLORA_THEME_TEST_HOOKS VELLORA_CONFLICT_TEST_HOOKS VELLORA_REMOTE_IMAGE_TEST_HOOKS
INCLUDEPATH += $$PWD/../src
