# Turns a suite configuration (test_docview.pri / test_app.pri, included first)
# into a static library of its shared sources, built once per build root and
# linked by every suite that sets VELLORA_TEST_LIB to the same name. The sources
# are compiled with exactly the suites' DEFINES, QT modules and include paths;
# resources, the bridge and MicroTeX stay with the suites that link them.
TEMPLATE = lib
CONFIG += staticlib
CONFIG -= testcase
RESOURCES =
LIBS =
PRE_TARGETDEPS =
# Keep qmake's -fPIC for the library objects: Qt on Linux x86_64 is built with
# -reduce-relocations and requires position-independent code (the suites'
# own objects get it through QMAKE_CXXFLAGS_APP); without it the linked
# suites crash at startup.
