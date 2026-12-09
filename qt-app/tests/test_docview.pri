include($$PWD/test_common.pri)
DEFINES += VELLORA_TEST_HAS_DOCVIEW
QT += svg network
include($$PWD/../bridge.pri)
include($$PWD/../math.pri)
RESOURCES += $$PWD/../resources.qrc
SOURCES += \
    $$PWD/../src/bridge.cpp \
    $$PWD/../src/code_highlight.cpp \
    $$PWD/../src/document_view.cpp \
    $$PWD/../src/document_accessibility.cpp \
    $$PWD/../src/remote_images.cpp
HEADERS += \
    $$PWD/../src/bridge.h \
    $$PWD/../src/code_highlight.h \
    $$PWD/../src/document_view.h \
    $$PWD/../src/document_accessibility.h \
    $$PWD/../src/image_decode.h \
    $$PWD/../src/remote_images.h \
    $$PWD/../src/theme.h
win32-msvc* {
    QMAKE_LFLAGS += /MANIFESTINPUT:$$shell_quote($$shell_path($$PWD/../windows.manifest))
    PRE_TARGETDEPS += $$quote($$PWD/../windows.manifest)
}
