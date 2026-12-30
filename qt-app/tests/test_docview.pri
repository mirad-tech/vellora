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
isEmpty(VELLORA_TEST_LIB):isEmpty(VELLORA_SKIP_DOCVIEW_SOURCES) {
    SOURCES += \
        $$PWD/../src/bridge.cpp \
        $$PWD/../src/code_highlight.cpp \
        $$PWD/../src/document_view.cpp \
        $$PWD/../src/document_view_build.cpp \
        $$PWD/../src/document_view_edit.cpp \
        $$PWD/../src/document_view_export.cpp \
        $$PWD/../src/document_view_math.cpp \
        $$PWD/../src/document_view_serialize.cpp \
        $$PWD/../src/document_view_wiki.cpp \
        $$PWD/../src/document_accessibility.cpp \
        $$PWD/../src/image_transfer.cpp \
        $$PWD/../src/share_card.cpp \
        $$PWD/../src/remote_images.cpp
    HEADERS += \
        $$PWD/../src/bridge.h \
        $$PWD/../src/code_highlight.h \
        $$PWD/../src/document_view.h \
        $$PWD/../src/document_view_internal.h \
        $$PWD/../src/document_accessibility.h \
        $$PWD/../src/image_decode.h \
        $$PWD/../src/image_transfer.h \
        $$PWD/../src/share_card.h \
        $$PWD/../src/remote_images.h \
        $$PWD/../src/theme.h
}
win32-msvc* {
    QMAKE_LFLAGS += /MANIFESTINPUT:$$shell_quote($$shell_path($$PWD/../windows.manifest))
    PRE_TARGETDEPS += $$quote($$PWD/../windows.manifest)
}
