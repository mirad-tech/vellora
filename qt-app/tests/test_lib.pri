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
# Same code generation as when the suites compiled these sources (qmake adds
# -fPIC to static libraries on Unix; the suites' own objects never had it).
QMAKE_CFLAGS_STATIC_LIB =
QMAKE_CXXFLAGS_STATIC_LIB =
