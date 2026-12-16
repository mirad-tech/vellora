# Math rendering: the MicroTeX static library (third_party/microtex), built by
# build.sh / build.ps1 into <build root>/microtex before the app and tests, and
# its fonts as resources. MICROTEX_DIR may be set on the qmake command line.
isEmpty(MICROTEX_DIR): MICROTEX_DIR = $$clean_path($$OUT_PWD/../microtex)
MICROTEX_SRC = $$clean_path($$PWD/../third_party/microtex)
INCLUDEPATH += $$MICROTEX_SRC/src
win32 {
    MICROTEX_LIB = $$MICROTEX_DIR/microtex.lib
} else {
    MICROTEX_LIB = $$MICROTEX_DIR/libmicrotex.a
}
PRE_TARGETDEPS += $$quote($$MICROTEX_LIB)
LIBS += $$quote($$MICROTEX_LIB)
RESOURCES += $$MICROTEX_SRC/microtex.qrc
# A test suite that links the shared test library (tests/test_lib_*.pro) gets
# math_render from it and sets VELLORA_MATH_LINK_ONLY.
isEmpty(VELLORA_MATH_LINK_ONLY) {
    SOURCES += $$PWD/src/math_render.cpp
    HEADERS += $$PWD/src/math_render.h
}
