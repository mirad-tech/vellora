include($$PWD/test_common.pri)
TARGET = vellora-highlight-parity
SOURCES += highlight_parity.cpp $$PWD/../src/code_highlight.cpp
HEADERS += $$PWD/../src/code_highlight.h $$PWD/../src/theme.h
