include($$PWD/test_common.pri)
DEFINES += VELLORA_TEST_HAS_DOCVIEW
QT += svg network
# A suite that sets VELLORA_TEST_LIB (docview or app) before including this file
# links the shared sources below from tests/test_lib_<name>.pro, which
# build.ps1 / build.sh build once into <build root>/test-lib-<name> with this
# same configuration, instead of compiling them again. All *_TEST_HOOKS macros
# are defined uniformly in test_common.pri so suites that use them share the
# same library without ODR mismatches.
!isEmpty(VELLORA_TEST_LIB) {
    VELLORA_TEST_LIB_DIR = $$clean_path($$OUT_PWD/../test-lib-$${VELLORA_TEST_LIB})
    win32 {
        VELLORA_TEST_LIB_FILE = $$VELLORA_TEST_LIB_DIR/vellora-test-lib-$${VELLORA_TEST_LIB}.lib
    } else {
        VELLORA_TEST_LIB_FILE = $$VELLORA_TEST_LIB_DIR/libvellora-test-lib-$${VELLORA_TEST_LIB}.a
    }
    # Before bridge.pri and math.pri: the library needs the bridge and MicroTeX.
    LIBS += $$quote($$VELLORA_TEST_LIB_FILE)
    PRE_TARGETDEPS += $$quote($$VELLORA_TEST_LIB_FILE)
    # test-lib-app builds only app-layer files and relies on test-lib-docview.
    equals(VELLORA_TEST_LIB, app) {
        VELLORA_DOCVIEW_LIB_DIR = $$clean_path($$OUT_PWD/../test-lib-docview)
        win32 {
            VELLORA_DOCVIEW_LIB_FILE = $$VELLORA_DOCVIEW_LIB_DIR/vellora-test-lib-docview.lib
        } else {
            VELLORA_DOCVIEW_LIB_FILE = $$VELLORA_DOCVIEW_LIB_DIR/libvellora-test-lib-docview.a
        }
        LIBS += $$quote($$VELLORA_DOCVIEW_LIB_FILE)
        PRE_TARGETDEPS += $$quote($$VELLORA_DOCVIEW_LIB_FILE)
    }
    VELLORA_MATH_LINK_ONLY = 1
}
include($$PWD/../bridge.pri)
include($$PWD/../math.pri)
RESOURCES += $$PWD/../resources.qrc
isEmpty(VELLORA_TEST_LIB) {
    include($$PWD/../sources.pri)
    isEmpty(VELLORA_SKIP_DOCVIEW_SOURCES) {
        SOURCES += $$DOCVIEW_SOURCES
        HEADERS += $$DOCVIEW_HEADERS
    }
}
win32-msvc* {
    QMAKE_LFLAGS += /MANIFESTINPUT:$$shell_quote($$shell_path($$PWD/../windows.manifest))
    PRE_TARGETDEPS += $$quote($$PWD/../windows.manifest)
}
