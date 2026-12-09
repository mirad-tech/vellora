include($$PWD/test_common.pri)
QT += svg network
TARGET = vellora-chrome-accessibility-regressions
include($$PWD/../bridge.pri)
RESOURCES += $$PWD/../resources.qrc
SOURCES += chrome_accessibility_regressions.cpp $$PWD/../src/bridge.cpp $$PWD/../src/chrome.cpp
HEADERS += $$PWD/../src/bridge.h $$PWD/../src/chrome.h $$PWD/../src/image_decode.h $$PWD/../src/theme.h
win32-msvc* {
    QMAKE_LFLAGS += /MANIFESTINPUT:$$shell_quote($$shell_path($$PWD/../windows.manifest))
    PRE_TARGETDEPS += $$quote($$PWD/../windows.manifest)
}
