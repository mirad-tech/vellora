# MicroTeX (MIT) LaTeX math renderer, Qt backend, built once as a static
# library next to the app and test projects (see qt-app/math.pri).
TEMPLATE = lib
CONFIG += staticlib c++17 warn_off
CONFIG -= debug_and_release
QT += core gui
TARGET = microtex
DESTDIR = $$OUT_PWD
DEFINES += BUILD_QT NOMINMAX
INCLUDEPATH += $$PWD/src $$PWD/tinyxml2
msvc: QMAKE_CXXFLAGS += /utf-8 /bigobj /MP

SOURCES += \
    $$PWD/src/atom/atom_basic.cpp \
    $$PWD/src/atom/atom_char.cpp \
    $$PWD/src/atom/atom_impl.cpp \
    $$PWD/src/atom/atom_matrix.cpp \
    $$PWD/src/atom/atom_row.cpp \
    $$PWD/src/atom/atom_space.cpp \
    $$PWD/src/atom/colors_def.cpp \
    $$PWD/src/atom/unit_conversion.cpp \
    $$PWD/src/box/box.cpp \
    $$PWD/src/box/box_factory.cpp \
    $$PWD/src/box/box_group.cpp \
    $$PWD/src/box/box_single.cpp \
    $$PWD/src/core/core.cpp \
    $$PWD/src/core/formula.cpp \
    $$PWD/src/core/formula_def.cpp \
    $$PWD/src/core/glue.cpp \
    $$PWD/src/core/localized_num.cpp \
    $$PWD/src/core/macro.cpp \
    $$PWD/src/core/macro_def.cpp \
    $$PWD/src/core/macro_impl.cpp \
    $$PWD/src/core/parser.cpp \
    $$PWD/src/fonts/alphabet.cpp \
    $$PWD/src/fonts/font_basic.cpp \
    $$PWD/src/fonts/font_info.cpp \
    $$PWD/src/fonts/fonts.cpp \
    $$PWD/src/utils/string_utils.cpp \
    $$PWD/src/utils/utf.cpp \
    $$PWD/src/utils/utils.cpp \
    $$PWD/src/res/builtin/formula_mappings.res.cpp \
    $$PWD/src/res/builtin/symbol_mapping.res.cpp \
    $$PWD/src/res/builtin/tex_param.res.cpp \
    $$PWD/src/res/builtin/tex_symbols.res.cpp \
    $$PWD/src/res/font/bi10.def.cpp \
    $$PWD/src/res/font/bx10.def.cpp \
    $$PWD/src/res/font/cmbsy10.def.cpp \
    $$PWD/src/res/font/cmbx10.def.cpp \
    $$PWD/src/res/font/cmbxti10.def.cpp \
    $$PWD/src/res/font/cmex10.def.cpp \
    $$PWD/src/res/font/cmmi10.def.cpp \
    $$PWD/src/res/font/cmmi10_unchanged.def.cpp \
    $$PWD/src/res/font/cmmib10.def.cpp \
    $$PWD/src/res/font/cmmib10_unchanged.def.cpp \
    $$PWD/src/res/font/cmr10.def.cpp \
    $$PWD/src/res/font/cmss10.def.cpp \
    $$PWD/src/res/font/cmssbx10.def.cpp \
    $$PWD/src/res/font/cmssi10.def.cpp \
    $$PWD/src/res/font/cmsy10.def.cpp \
    $$PWD/src/res/font/cmti10.def.cpp \
    $$PWD/src/res/font/cmti10_unchanged.def.cpp \
    $$PWD/src/res/font/cmtt10.def.cpp \
    $$PWD/src/res/font/dsrom10.def.cpp \
    $$PWD/src/res/font/eufb10.def.cpp \
    $$PWD/src/res/font/eufm10.def.cpp \
    $$PWD/src/res/font/i10.def.cpp \
    $$PWD/src/res/font/moustache.def.cpp \
    $$PWD/src/res/font/msam10.def.cpp \
    $$PWD/src/res/font/msbm10.def.cpp \
    $$PWD/src/res/font/r10.def.cpp \
    $$PWD/src/res/font/r10_unchanged.def.cpp \
    $$PWD/src/res/font/rsfs10.def.cpp \
    $$PWD/src/res/font/sb10.def.cpp \
    $$PWD/src/res/font/sbi10.def.cpp \
    $$PWD/src/res/font/si10.def.cpp \
    $$PWD/src/res/font/special.def.cpp \
    $$PWD/src/res/font/ss10.def.cpp \
    $$PWD/src/res/font/stmary10.def.cpp \
    $$PWD/src/res/font/tt10.def.cpp \
    $$PWD/src/res/parser/font_parser.cpp \
    $$PWD/src/res/parser/formula_parser.cpp \
    $$PWD/src/res/reg/builtin_font_reg.cpp \
    $$PWD/src/res/reg/builtin_syms_reg.cpp \
    $$PWD/src/res/sym/amsfonts.def.cpp \
    $$PWD/src/res/sym/amssymb.def.cpp \
    $$PWD/src/res/sym/base.def.cpp \
    $$PWD/src/res/sym/stmaryrd.def.cpp \
    $$PWD/src/res/sym/symspecial.def.cpp \
    $$PWD/src/latex.cpp \
    $$PWD/src/render.cpp \
    $$PWD/src/platform/qt/graphic_qt.cpp \
    $$PWD/tinyxml2/tinyxml2.cpp

HEADERS += \
    $$PWD/src/atom/atom.h \
    $$PWD/src/atom/atom_basic.h \
    $$PWD/src/atom/atom_char.h \
    $$PWD/src/atom/atom_impl.h \
    $$PWD/src/atom/atom_matrix.h \
    $$PWD/src/atom/atom_row.h \
    $$PWD/src/atom/atom_space.h \
    $$PWD/src/box/box.h \
    $$PWD/src/box/box_factory.h \
    $$PWD/src/box/box_group.h \
    $$PWD/src/box/box_single.h \
    $$PWD/src/common.h \
    $$PWD/src/config.h \
    $$PWD/src/core/core.h \
    $$PWD/src/core/formula.h \
    $$PWD/src/core/glue.h \
    $$PWD/src/core/macro.h \
    $$PWD/src/core/macro_impl.h \
    $$PWD/src/core/parser.h \
    $$PWD/src/fonts/alphabet.h \
    $$PWD/src/fonts/font_basic.h \
    $$PWD/src/fonts/font_info.h \
    $$PWD/src/fonts/font_reg.h \
    $$PWD/src/fonts/fonts.h \
    $$PWD/src/fonts/symbol_reg.h \
    $$PWD/src/fonts/tex_font.h \
    $$PWD/src/graphic/graphic.h \
    $$PWD/src/graphic/graphic_basic.h \
    $$PWD/src/latex.h \
    $$PWD/src/platform/qt/graphic_qt.h \
    $$PWD/src/render.h \
    $$PWD/src/res/font_def.res.h \
    $$PWD/src/res/parser/font_parser.h \
    $$PWD/src/res/parser/formula_parser.h \
    $$PWD/src/res/reg/builtin_font_reg.h \
    $$PWD/src/res/reg/builtin_syms_reg.h \
    $$PWD/src/res/symbol_def.res.h \
    $$PWD/src/utils/dict_tree.h \
    $$PWD/src/utils/enums.h \
    $$PWD/src/utils/exceptions.h \
    $$PWD/src/utils/indexed_arr.h \
    $$PWD/src/utils/log.h \
    $$PWD/src/utils/nums.h \
    $$PWD/src/utils/string_utils.h \
    $$PWD/src/utils/utf.h \
    $$PWD/src/utils/utils.h \
    $$PWD/tinyxml2/tinyxml2.h
