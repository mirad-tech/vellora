# Shared sources of the application suites (VELLORA_TEST_LIB = app).
# Docview sources come from test_lib_docview so they are not compiled twice.
VELLORA_SKIP_DOCVIEW_SOURCES = 1
VELLORA_MATH_LINK_ONLY = 1
include($$PWD/test_app.pri)
include($$PWD/test_lib.pri)
TARGET = vellora-test-lib-app
