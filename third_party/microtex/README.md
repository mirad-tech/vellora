# MicroTeX (vendored)

LaTeX math renderer used for `$...$` and `$$...$$` in the document view.

- Upstream: https://github.com/NanoMichael/MicroTeX, commit `0e3707f6dafebb121d98b53c64364d16fefe481d` (2024-08-06), MIT (`LICENSE`).
- Only the library sources (`src/`, Qt backend), the TeX fonts (`res/fonts`) and their licenses (`licenses/`) are kept; samples, other backends, Greek/Cyrillic XML resources and build files are not.
- `tinyxml2/`: TinyXML-2 10.0.0, zlib license, needed by MicroTeX's resource parsers.
- `microtex.pro` builds it as a static library; `microtex.qrc` puts the fonts under `:/microtex` (linked by `qt-app/math.pri`).

Local changes:

1. `src/platform/qt/graphic_qt.cpp`: text is drawn as glyph outlines at a 256 px em and scaled back. Upstream draws ~1 pt fonts through a scaled painter, which FreeType fails to rasterize and which mis-sizes glyphs (points versus pixels).
2. `src/platform/qt/graphic_qt.{h,cpp}`: `reset()` returns to the painter's transform at construction, not the identity, so drawing inside a scrolled view stays in place.
3. `src/latex.cpp`: a Qt resource root (`:/...`) is used as is; the filesystem, `XDG_DATA_DIRS` and `HOME` are never searched for other resources.
4. `src/core/macro_def.cpp`: `\pmb` is an alias of `\boldsymbol`.
5. `src/atom/atom_impl.cpp`: `\cancel` slants from bottom left to top right and `\bcancel` the other way, as in LaTeX (upstream had them flipped, since y grows downward).
6. `src/platform/qt/graphic_qt.cpp`: lines (as in `\cancel`) are drawn at least one device pixel wide, so they do not fade out at text size.
7. `src/platform/qt/graphic_qt.cpp`: text fonts (`\text{...}`) are sized in pixels, not points, so text matches the math around it.
8. `src/core/macro_impl.h`: `\limits`, `\nolimits` and `\normal` with nothing before them no longer crash.
9. `src/core/macro_impl.cpp`, `src/core/parser.cpp`: `\kern` with no length no longer crashes, and a length at the very end of a formula keeps its last character.
10. `src/fonts/font_info.cpp`: a character with no extension is no longer treated as extensible, so a big operator used as a delimiter (`\Bigg\int`) no longer crashes.
11. `src/core/macro_impl.h`: `\multicolumn` outside a table is an error, and a style switch followed by `\over` or `\hline` (`\scriptstyle\over`) no longer crashes.
12. `src/atom/atom_basic.cpp`: scripts on an accent over nothing (`\ddot\hline''`) no longer crash.
13. `src/core/macro_impl.h`: `\mathop`, `\mathrel` and the other type commands, and style switches, no longer crash when their group comes out empty (`\mathop{\over}`).
14. `src/core/macro_impl.{h,cpp}`: `\above` and `\abovewithdelims` without a thickness are an error instead of recursing until the stack runs out.
15. `src/atom/atom_basic.h`: an under/over construction with no base (`\b\hdotsfor{}\]`) no longer crashes.
16. `src/atom/atom_impl.{h,cpp}`, `src/core/macro_{def.cpp,impl.h}`: new `\oiint` and `\oiiint` (`\iint`/`\iiint` with an oval drawn over them, as the fonts have no such glyph) and `\dashrightarrow`, `\dasharrow`, `\dashleftarrow` (drawn dashes and head, the size of `\rightarrow`).

`\ce{...}` and `\pu{...}` (mhchem), `\color{...}` used as a switch, and `\tag`, `\tag*`, `\notag`, `\nonumber` are handled before MicroTeX sees the formula, in `qt-app/src/math_render.cpp`. The same file rewrites commands MicroTeX lacks to ones it has (`\bm`, `\coloneqq`, `\xRightarrow` and the other extensible arrows, `align*` and the other starred environments, `dcases`, `rcases`, `\cancelto`, `\braket`, `\mkern`, `\verb`, `\unicode` and more), and turns away formulas with unclosed braces or environments, which MicroTeX could crash on.
