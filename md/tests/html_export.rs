//! Snapshot tests of the HTML export (`vellora_md::html`).
//!
//! Each case's body HTML is compared with `tests/snapshots/<name>.html`. Run
//! with `VELLORA_UPDATE_SNAPSHOTS=1` to rewrite the snapshots after an
//! intended change, then review the diff.

use std::path::PathBuf;

use vellora_md::html::{export, Part};

fn snapshot(name: &str, source: &str) -> String {
  let html = export(source).to_html();
  let path = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("tests/snapshots").join(format!("{name}.html"));
  if std::env::var_os("VELLORA_UPDATE_SNAPSHOTS").is_some() {
    std::fs::write(&path, &html).unwrap();
  }
  // A Windows checkout may turn the snapshot's line endings into CRLF.
  let expected = std::fs::read_to_string(&path)
    .unwrap_or_else(|_| panic!("missing snapshot {}; run with VELLORA_UPDATE_SNAPSHOTS=1", path.display()))
    .replace("\r\n", "\n");
  assert_eq!(html, expected, "snapshot {name} differs");
  html
}

#[test]
fn table() {
  let html = snapshot(
    "table",
    "| 名称 | 数量 | 备注 |\n|:-----|-----:|:----:|\n| 苹果 | 3 | **新鲜** |\n| 梨 | 12 | `code` \\| 竖线 |\n",
  );
  assert!(html.contains("<table>"));
  assert!(html.contains("style=\"text-align: right\""));
}

#[test]
fn task_list() {
  let html = snapshot("task_list", "- [x] 已完成\n- [ ] 未完成\n  - [ ] 嵌套\n- 普通项\n");
  assert!(html.contains("type=\"checkbox\""));
  assert!(html.contains("checked=\"\""));
}

#[test]
fn footnotes() {
  let html =
    snapshot("footnotes", "正文有一个脚注[^note]，还有第二个[^2]。\n\n[^note]: 脚注内容。\n[^2]: 第二条。\n");
  assert!(html.contains("footnote-reference"));
  assert!(html.contains("footnote-definition"));
}

#[test]
fn raw_image_sources_are_exported_without_losing_attributes() {
  let doc = export("<div><img width=\"32\" src=\"a&amp;b.png\"></div>\n\ninline <img src=\"b.png\">");
  let sources: Vec<_> = doc
    .parts
    .iter()
    .filter_map(|part| match part {
      Part::ImageSource(src) => Some(src.as_str()),
      _ => None,
    })
    .collect();
  assert_eq!(sources, ["a&b.png", "b.png"]);
  assert!(doc.to_html().contains("<img width=\"32\" src=\"a&amp;b.png\">"));
}

#[test]
fn responsive_images_keep_candidates_and_filter_unsafe_urls() {
  let doc = export(concat!(
    "<picture><source media=\"(prefers-color-scheme: dark)\" srcset=\"dark.png, dark@2.png 2x\">",
    "<img srcset=\"data:image/png;base64,AA== 1x, file:///bad.png 2x, a&amp;b.png 3x\" src=\"light.png\"></picture>",
  ));
  assert_eq!(doc.blocked_images, 1);
  let sets: Vec<_> = doc
    .parts
    .iter()
    .filter_map(|part| match part {
      Part::ImageSourceSet(set) => Some(set),
      _ => None,
    })
    .collect();
  assert_eq!(sets.len(), 2);
  assert_eq!(sets[0], &[("dark.png".into(), "".into()), ("dark@2.png".into(), "2x".into())]);
  assert_eq!(sets[1], &[("data:image/png;base64,AA==".into(), "1x".into()), ("a&b.png".into(), "3x".into())]);
  assert!(doc.to_html().contains("srcset=\"data:image/png;base64,AA== 1x, a&amp;b.png 3x\""));
  assert!(!export("<img srcset=\"javascript:bad 1x\">").to_html().contains("srcset="));
}

#[test]
fn raw_html() {
  let html = snapshot(
    "raw_html",
    "<div align=\"center\">\n  <img src=\"logo.png\" width=\"80\">\n</div>\n\n段落里有 <kbd>Ctrl</kbd> 和 <span style=\"color:red\">红字</span>。\n\n<!-- 注释 -->\n",
  );
  assert!(html.contains("<div align=\"center\">\n  <img src=\"logo.png\" width=\"80\">\n</div>"));
  assert!(html.contains("<kbd>Ctrl</kbd>"));
  assert!(html.contains("<!-- 注释 -->"));
}

#[test]
fn chinese() {
  let html = snapshot(
    "chinese",
    "# 第一章 开始\n\n中文段落，包含**粗体**、*斜体*、~~删除线~~和[链接](https://example.com/路径)。\n\n## 第一章 开始\n\n> 引用：“你好”\n",
  );
  assert!(html.contains("<h1 id=\"heading-第一章-开始\">"));
  assert!(html.contains("<h2 id=\"heading-第一章-开始-2\">"));
  assert_eq!(export("# 第一章 开始\n").title.as_deref(), Some("第一章 开始"));
}

#[test]
fn front_matter() {
  let source = "---\ntitle: 不应输出\ntags: [a, b]\n---\n\n# 正文标题\n\n内容\n";
  let html = snapshot("front_matter", source);
  assert!(!html.contains("不应输出"));
  assert!(!html.contains("<hr"));
  assert!(html.starts_with("<h1"));
  // CRLF and a byte order mark make no difference.
  assert_eq!(export(&format!("\u{feff}{}", source.replace('\n', "\r\n"))).to_html(), html);
}

#[test]
fn code_math_and_images_are_parts() {
  let doc = export(
    "质能 $E=mc^2$ 与\n\n$$\n\\int_0^1 x\\,dx\n$$\n\n```rust title\nfn main() {}\n```\n\n![图 *一*](img/a.png \"标题\") ![](https://example.com/b.svg)\n",
  );
  let specials: Vec<&Part> = doc.parts.iter().filter(|p| !matches!(p, Part::Html(_))).collect();
  assert_eq!(
    specials,
    vec![
      &Part::Math { tex: "E=mc^2".into(), display: false },
      &Part::Math { tex: "\n\\int_0^1 x\\,dx\n".into(), display: true },
      &Part::Code { text: "fn main() {}\n".into(), language: "rust".into() },
      &Part::Image { src: "img/a.png".into(), alt: "图 一".into(), title: "标题".into() },
      &Part::Image { src: "https://example.com/b.svg".into(), alt: String::new(), title: String::new() },
    ]
  );
  snapshot(
    "code_math_images",
    "质能 $E=mc^2$ 与\n\n$$\n\\int_0^1 x\\,dx\n$$\n\n```rust title\nfn main() { println!(\"<&>\"); }\n```\n\n![图 *一*](img/a.png \"标题\")\n",
  );
}

#[test]
fn title_is_the_first_heading() {
  assert_eq!(export("正文\n\n## 小节 `code`\n\n# 大标题\n").title.as_deref(), Some("小节 code"));
  assert_eq!(export("没有标题\n").title, None);
}

#[test]
fn callout() {
  let html = snapshot("callout", "> [!NOTE]\n> 说明正文。\n\n> [!WARNING] 注意事项\n> 小心边界。\n");
  assert!(html.contains("callout-note"));
  assert!(html.contains("callout-warning"));
}

#[test]
fn wikilinks() {
  let html = snapshot("wikilinks", "# 总览\n\n参考 [[相关笔记|别名]] 与 [[#总览]]。\n");
  assert!(html.contains("href=\"#heading-总览\""));
  assert!(html.contains("<span class=\"wiki-link\">别名</span>"));
}

#[test]
fn large_document_exports_quickly() {
  let block =
    "## 小节\n\n一段中文正文，带 **粗体** 和 `代码` 以及 $x^2$。\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\n";
  let source = block.repeat(2 * 1024 * 1024 / block.len());
  let started = std::time::Instant::now();
  let doc = export(&source);
  assert!(doc.parts.len() > 1000);
  assert!(started.elapsed().as_secs() < 20);
}
