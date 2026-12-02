#!/usr/bin/env python3
"""Writes the deterministic Markdown documents the memory budget job opens.

Every document repeats the same section (Chinese and English paragraphs, a
heading, nested and task lists, a table, a code block and a quote) under a
numbered heading, so the only thing that differs between sizes is length:

  small.md   ~8.6 KB    (11 sections)
  medium.md  ~118 KB    (150 sections)
  large.md   ~1.2 MB    (1500 sections)
  xlarge.md  ~5.5 MB    (7000 sections)

Usage: gen_docs.py OUTPUT_DIR
"""
import pathlib
import sys

SIZES = {"small": 11, "medium": 150, "large": 1500, "xlarge": 7000}

CHINESE = "这是一段中文正文，用来测试排版和输入法相关的内存占用。Vellora 是一个 Markdown 阅读与编辑器。"

SECTION = (
    "## 第 {n} 节 Section {n}\n\n"
    + CHINESE * 3 + "\n\n"
    "Lorem ipsum dolor sit amet, **bold**, *italic*, `code`, [link](https://example.com).\n\n"
    "- 项目一\n- 项目二\n  - 子项\n- [x] 任务完成\n- [ ] 任务未完成\n\n"
    "| 列 A | 列 B | 列 C |\n|---|---|---|\n"
    + "".join(f"| {i} | 值{i} | {i * i} |\n" for i in range(5)) + "\n"
    "```rust\nfn main() {{\n    println!(\"hello {{}}\", 42);\n}}\n```\n\n"
    "> 引用：内存测试。\n\n"
)


def document(sections: int) -> str:
    return "# 测试文档\n\n" + "".join(SECTION.format(n=n) for n in range(sections))


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    out = pathlib.Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    for name, sections in SIZES.items():
        path = out / f"{name}.md"
        # newline="\n": identical bytes on Windows and Linux.
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(document(sections))
        print(f"{path}: {path.stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
