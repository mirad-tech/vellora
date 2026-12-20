Qt 6.12.1 dynamic-library licensing and source information

Qt is a third-party project, not covered by Vellora's MIT license. This directory
includes upstream LGPL/GPL texts fetched verbatim from the Qt v6.12.1 source tag.
Applicable module and bundled third-party license/notice requirements must be
reviewed before redistribution.

Official source archives (including third-party notices in their source trees):
https://download.qt.io/archive/qt/6.12/6.12.1/submodules/
https://code.qt.io/cgit/qt/qtbase.git/tree/LICENSES?h=v6.12.1
https://code.qt.io/cgit/qt/qtsvg.git/tree/LICENSES?h=v6.12.1
https://code.qt.io/cgit/qt/qtimageformats.git/tree/LICENSES?h=v6.12.1
https://doc.qt.io/qt-6.12/licenses-used-in-qt.html
https://www.qt.io/licensing/open-source-lgpl-obligations

The Qt libraries are dynamically linked and replaceable. Do not impose terms
prohibiting reverse engineering needed to debug modifications to LGPL libraries.
Provide the corresponding library sources/required offers and all applicable
third-party notices when making a release; URLs alone do not replace obligations.

The Microsoft VC runtime DLLs come from the installed Visual Studio redistributable
folder, not from the Windows system folder. Their use/redistribution is governed by
Microsoft's Visual Studio license and distributable-code list:
https://learn.microsoft.com/visualstudio/releases/2022/redistribution

Math rendering (statically linked, not Qt)

MicroTeX-MIT.txt          MicroTeX (https://github.com/NanoMichael/MicroTeX, commit 0e3707f), MIT
tinyxml2-Zlib.txt         TinyXML-2 10.0.0 (https://github.com/leethomason/tinyxml2), zlib
MicroTeX-fonts-Knuth.txt  Computer Modern fonts bundled with MicroTeX, Knuth license
MicroTeX-fonts-OFL.txt    AMS Euler (eufb10, eufm10) bundled with MicroTeX, SIL OFL 1.1
MicroTeX-fonts-dsrom.txt  dsrom10 bundled with MicroTeX
See third_party/microtex/README.md in the Vellora source for local changes.

Motion (compiled in, not Qt)

Rune-MIT.txt              Spring maths and motion presets ported from Rune
                          (https://github.com/anomalyco/rune, crates/rune-motion), MIT
