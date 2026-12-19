use super::*;
use crate::plan::plan_json;
use crate::wiki::{note_key, relative_targets, wiki_rewrite_file_in, wiki_scan_json};

fn read_result(raw: *mut c_char) -> Value {
  assert!(!raw.is_null());
  let result = serde_json::from_str(unsafe { CStr::from_ptr(raw) }.to_str().unwrap()).unwrap();
  unsafe { vellora_free(raw) };
  result
}

fn unique_temp_path(prefix: &str) -> std::path::PathBuf {
  std::env::temp_dir().join(format!(
    "{prefix}-{}-{}",
    std::process::id(),
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()
  ))
}

mod plan_tests {
  #[test]
  fn task_leading_marks_survive_plan() {
    let source = "- [ ] **bold** `code` end\n  - [x] **nested *marks***\n";
    let document = vellora_md::parse(source);
    let plan = plan_json(&document);
    let runs = &plan["blocks"][0]["items"][0][0]["runs"];
    assert_eq!(runs[0]["text"], "bold");
    assert_eq!(runs[0]["bold"], true);
    assert!(runs.as_array().unwrap().iter().any(|r| r["text"] == "code" && r["kind"] == "code"));
    let nested = &plan["blocks"][0]["items"][0][1]["items"][0][0]["runs"];
    assert_eq!(nested[0]["text"], "nested ");
    assert_eq!(nested[0]["bold"], true);
    assert_eq!(nested[1]["text"], "marks");
    assert_eq!(nested[1]["bold"], true);
    assert_eq!(nested[1]["italic"], true);
  }

  #[test]
  fn structured_task_plan_aligns_states_and_keeps_source() {
    let source = "- [ ] todo `code`\n- normal\n- [X] done\n  1. [x] child [link](https://example.com)\n";
    let plan = plan_json(&vellora_md::parse(source));
    let list = &plan["blocks"][0];
    assert_eq!(list["type"], "list");
    assert_eq!(list["tasks"], json!([false, null, true]));
    assert_eq!(list["source"], source);
    assert_eq!(list["items"][2][1]["tasks"], json!([true]));
    assert_eq!(list["items"][2][1]["ordered"], true);
  }

  use super::*;

  #[test]
  fn html_export_reply_lists_parts_in_order() {
    let text = "---\ntitle: x\n---\n# 标题\n\n$a$ ![p](p.png)\n\n```js\nlet a;\n```\n";
    let reply = read_result(unsafe { vellora_export_html_n(text.as_ptr(), text.len()) });
    assert_eq!(reply["ok"], true);
    assert_eq!(reply["title"], "标题");
    let parts = reply["parts"].as_array().unwrap();
    assert_eq!(parts[0]["html"], "<h1 id=\"heading-标题\">标题</h1>\n<p>");
    assert_eq!(parts[1], json!({ "math": "a", "display": false }));
    assert_eq!(parts[3], json!({ "image": "p.png", "alt": "p", "title": "" }));
    assert_eq!(parts[5], json!({ "code": "let a;\n", "language": "js" }));
    let invalid = [0xffu8, 0xfe];
    let reply = read_result(unsafe { vellora_export_html_n(invalid.as_ptr(), invalid.len()) });
    assert_eq!(reply["ok"], false);
    assert_eq!(reply["code"], "INVALID_ARGUMENT");
    let reply = read_result(unsafe { vellora_export_html_n(std::ptr::null(), 0) });
    assert_eq!(reply, json!({ "ok": true, "title": null, "blockedImages": 0, "parts": [] }));
    let text = "![d](C:/p.png) <img src=\"javascript:x\">\n";
    let reply = read_result(unsafe { vellora_export_html_n(text.as_ptr(), text.len()) });
    assert_eq!(reply["blockedImages"], 2);
  }

  #[test]
  fn outline_ids_are_unique_and_match_the_html_export() {
    let text = concat!(
      "# A\n\n# A\n\n# A-2\n\n## Ｆｕｌｌ Ｗｉｄｔｈ\n\n## Ⅳ 章\n\n## x² 上标\n\n## ﬁle ①\n\n",
      "## हिन्दी भाषा\n\n## 公式 $x^2$ 标题\n\n## 图 ![替代](p.png) 尾\n\n<h2>B</h2>\n\n## B\n",
    );
    let plan = plan_json(&vellora_md::parse(text));
    let ids: Vec<&str> =
      plan["outline"].as_array().unwrap().iter().map(|h| h["id"].as_str().unwrap()).collect();
    assert_eq!(
      ids,
      [
        "heading-a",
        "heading-a-2",
        "heading-a-2-2",
        "heading-full-width",
        "heading-iv-章",
        "heading-x2-上标",
        "heading-file-1",
        "heading-हनद-भष",
        "heading-公式-x2-标题",
        "heading-图-替代-尾",
        "heading-b",
        "heading-b-2",
      ]
    );
    assert_eq!(plan["outline"][1]["segment"], 1);
    // The export names every heading as the outline does, the HTML block's
    // <h2> included.
    let reply = read_result(unsafe { vellora_export_html_n(text.as_ptr(), text.len()) });
    let html: String = reply["parts"].as_array().unwrap().iter().filter_map(|p| p["html"].as_str()).collect();
    for id in &ids {
      assert_eq!(html.matches(&format!(" id=\"{id}\"")).count(), 1, "{id}: {html}");
    }
    assert_eq!(html.matches(" id=\"").count(), ids.len(), "{html}");
  }

  #[test]
  fn export_plan_reports_a_yaml_header() {
    for (text, expected) in [
      ("---\ntitle: x\n---\n# T\n", true),
      ("\u{feff}---\r\ntitle: x\r\n---\r\n# T\r\n", true),
      ("---\rtitle: x\r---\r# T\r", true),
      ("---\n\ntitle: FM_B\n---\n# T\n", false),
      ("---\n# 不是元数据\n\n正文 PARA_C\n\n---\n\n后文\n", false),
      ("# T\n", false),
    ] {
      let reply = read_result(unsafe { vellora_export_plan_n(text.as_ptr(), text.len()) });
      assert_eq!(reply["ok"], true);
      assert_eq!(reply["frontMatter"], expected, "{text:?}");
      assert!(reply["plan"]["blocks"].is_array());
      if expected {
        assert_eq!(reply["plan"]["blocks"][0]["segment"], 0);
        // The header's lines are not headings of the outline.
        let outline = reply["plan"]["outline"].as_array().unwrap();
        assert_eq!(outline.len(), 1, "{outline:?}");
        assert_eq!(outline[0]["id"], "heading-t");
      }
    }
  }

  #[test]
  fn export_plan_numbers_footnotes_as_the_html_export() {
    // Adjacent definitions, a repeated reference, one in a heading and a table,
    // a definition before its first use, a Unicode label and a missing one.
    let text = "# 标题[^b]\n\n正文[^a] 再次[^a] 缺失[^none]。\n\n| 列 |\n|---|\n| 格[^注 1] |\n\n\
                [^c]: 先定义。\n[^a]: 第一条。\n[^b]: 第二条。\n[^注 1]: 第三条。\n\n后文[^c]\n";
    let reply = read_result(unsafe { vellora_export_plan_n(text.as_ptr(), text.len()) });
    let blocks = reply["plan"]["blocks"].as_array().unwrap();
    let mut refs = Vec::new();
    let mut defs = Vec::new();
    fn walk(value: &Value, refs: &mut Vec<(String, u64)>, defs: &mut Vec<(String, u64, String)>) {
      match value {
        Value::Object(map) => {
          if map.get("kind").and_then(Value::as_str) == Some("footnoteRef") {
            refs.push((map["label"].as_str().unwrap().to_string(), map["number"].as_u64().unwrap()));
          }
          if map.get("type").and_then(Value::as_str) == Some("footnote") {
            let text = map["blocks"][0]["runs"][0]["text"].as_str().unwrap_or_default().to_string();
            defs.push((map["label"].as_str().unwrap().to_string(), map["number"].as_u64().unwrap(), text));
          }
          map.values().for_each(|child| walk(child, refs, defs));
        }
        Value::Array(items) => items.iter().for_each(|child| walk(child, refs, defs)),
        _ => {}
      }
    }
    blocks.iter().for_each(|block| walk(block, &mut refs, &mut defs));
    let refs: Vec<(&str, u64)> = refs.iter().map(|(label, number)| (label.as_str(), *number)).collect();
    assert_eq!(refs, [("b", 1), ("a", 2), ("a", 2), ("注 1", 3), ("c", 4)]);
    let defs: Vec<(&str, u64, &str)> =
      defs.iter().map(|(label, number, text)| (label.as_str(), *number, text.as_str())).collect();
    assert_eq!(
      defs,
      [("c", 4, "先定义。"), ("a", 2, "第一条。"), ("b", 1, "第二条。"), ("注 1", 3, "第三条。")]
    );
    // The heading's id and title leave the reference out, as the HTML does.
    assert_eq!(reply["plan"]["outline"][0]["id"], "heading-标题");
    assert_eq!(reply["plan"]["outline"][0]["text"], "标题");
    // The HTML export gives every footnote the same number.
    let html = read_result(unsafe { vellora_export_html_n(text.as_ptr(), text.len()) });
    let html: String = html["parts"].as_array().unwrap().iter().filter_map(|p| p["html"].as_str()).collect();
    for (label, number) in [("b", 1), ("a", 2), ("注 1", 3), ("c", 4)] {
      assert!(html.contains(&format!("<a href=\"#{label}\">{number}</a>")), "{label}: {html}");
      assert!(
        html.contains(&format!("id=\"{label}\"><sup class=\"footnote-definition-label\">{number}<")),
        "{html}"
      );
    }
    assert!(html.contains(" id=\"heading-标题\""), "{html}");
    assert!(html.contains("[^none]"));
    // The editor's own model keeps them as authored.
    let editor = plan_json(&vellora_md::parse(text)).to_string();
    assert!(!editor.contains("footnote"), "{editor}");
  }

  #[test]
  fn wrapper_only_html_is_hidden_and_aligns_the_blocks_it_wraps() {
    let source =
      "<div align=\"center\">\n\n# Title\n\ntext\n\n<p>\n  <img src=\"a.png\" />\n</p>\n\n</div>\n\nafter\n";
    let plan = plan_json(&vellora_md::parse(source));
    let blocks = plan["blocks"].as_array().unwrap();
    assert_eq!(blocks[0]["hidden"], true, "{plan}");
    assert_eq!(blocks[1]["align"], "center");
    assert_eq!(blocks[2]["align"], "center");
    assert_eq!(blocks[3]["type"], "raw");
    assert!(blocks[3]["hidden"] != true);
    assert_eq!(blocks[3]["align"], "center");
    assert_eq!(blocks[4]["hidden"], true);
    assert!(blocks[5].get("align").is_none(), "{plan}");
    let table =
      plan_json(&vellora_md::parse("<div align=\"center\">\n\n| a | b |\n|:-:|--:|\n| 1 | 2 |\n\n</div>\n"));
    assert_eq!(table["blocks"][1]["align"], json!(["center", "right"]), "{table}");
    for text in ["<div>text</div>\n", "<div><img src=a.png></div>\n", "<br>\n"] {
      let plan = plan_json(&vellora_md::parse(text));
      assert!(plan["blocks"].as_array().unwrap().iter().all(|b| b["hidden"] != true), "{text}: {plan}");
    }
  }

  #[test]
  fn raw_previews_carry_alignment_and_picture_theme_sources() {
    let source = "<p align=\"center\">\n<picture>\n<source media=\"(prefers-color-scheme: dark)\" srcset=\"d.webp\" />\n<source media=\"(prefers-color-scheme: light)\" srcset=\"l.webp 1x, l2.webp 2x\" />\n<img src=\"d.webp\" alt=\"hero\" />\n</picture>\n</p>\n";
    let plan = plan_json(&vellora_md::parse(source));
    let preview = &plan["blocks"][0]["preview"]["blocks"][0];
    assert_eq!(preview["align"], "center", "{plan}");
    assert_eq!(preview["runs"].as_array().unwrap().len(), 1, "{plan}");
    let run = &preview["runs"][0];
    assert_eq!(run["kind"], "image", "{plan}");
    assert_eq!(run["srcDark"], "d.webp");
    assert_eq!(run["srcLight"], "l.webp");
  }

  #[test]
  fn nonvisual_definitions_and_comments_are_explicit_but_unknown_raw_is_not_hidden() {
    for source in
      ["[id]: https://example.com/ \"title\"\n", "<!-- note -->\n", "<!-- first\nsecond -->\n\n[id]: /path\n"]
    {
      let plan = plan_json(&vellora_md::parse(source));
      for block in plan["blocks"].as_array().unwrap() {
        assert_eq!(block["hidden"], true, "{source}: {plan}");
        assert!(block["source"].as_str().is_some());
      }
    }
    for source in [
      "<script>hidden by sanitization</script>\n",
      "<!-- unclosed",
      "---\ntitle: metadata\n---\n",
      "<unknown>content</unknown>\n",
    ] {
      let plan = plan_json(&vellora_md::parse(source));
      assert!(plan["blocks"].as_array().unwrap().iter().all(|b| b["hidden"] != true), "{source}: {plan}");
    }
  }

  #[test]
  fn leading_front_matter_is_marked_and_gets_no_markdown_preview() {
    for source in
      ["---\nname: demo\ndescription: text\n---\n\n# Title\n", "\u{feff}---\r\nname: demo\r\n---\r\nbody\r\n"]
    {
      let plan = plan_json(&vellora_md::parse(source));
      let first = &plan["blocks"][0];
      assert_eq!(first["type"], "raw", "{plan}");
      assert_eq!(first["frontMatter"], true, "{plan}");
      assert!(first.get("preview").is_none(), "{plan}");
      assert!(first["hidden"] != true, "{plan}");
      assert!(first["text"].as_str().unwrap().starts_with("---\nname: demo"), "{plan}");
      assert!(
        plan["blocks"].as_array().unwrap().iter().skip(1).all(|b| b.get("frontMatter").is_none()),
        "{plan}"
      );
      // Keys must not reach the outline as setext headings.
      assert!(plan["outline"].as_array().unwrap().iter().all(|o| o["text"] != "name: demo"), "{plan}");
    }
    // Other raw blocks keep their Markdown preview.
    let plan = plan_json(&vellora_md::parse("body\n\n<div>raw</div>\n"));
    assert!(plan["blocks"].as_array().unwrap().iter().all(|b| b.get("frontMatter").is_none()), "{plan}");
    assert!(plan["blocks"][1].get("preview").is_some(), "{plan}");
  }

  #[test]
  fn yaml_shaped_front_matter_is_marked() {
    for source in [
      "---\ntitle: Demo\n---\nbody\n",
      "---\n# a comment\ntitle: Demo\ntags:\n  - one\n- two\n\nempty:\nurl: https://example.com/a:b\n---\n",
      "---\n\"quoted: key\": v\n'it''s': w\n\"\": empty\n...\nbody\n",
      "\u{feff}---\r\ntitle: x\r\n---\r\n",
    ] {
      let plan = plan_json(&vellora_md::parse(source));
      assert_eq!(plan["blocks"][0]["frontMatter"], true, "{source:?} {plan}");
    }
  }

  #[test]
  fn thematic_breaks_around_markdown_are_not_front_matter() {
    for source in [
      "---\n\n# Title\n\nBody\n\n---\n",
      "---\n\ntitle: blank line first\n---\n",
      "---\n# Title\n\nBody\n---\n",
      "---\n> quote: text\n---\n",
      "---\n* item: text\n---\n",
      "---\n[link]: https://example.com\n---\n",
      "---\n`code`: x\n---\n",
      "---\n  indented: first\n---\n",
      "---\n- item\n---\n",
      "---\ntitle: ok\nplain sentence\n---\n",
      "---\nhttps://example.com\n---\n",
      "---\n'open: quote\n---\n",
    ] {
      let plan = plan_json(&vellora_md::parse(source));
      let first = &plan["blocks"][0];
      assert!(first.get("frontMatter").is_none(), "{source:?} {plan}");
      assert!(first.get("preview").is_some(), "{source:?} {plan}");
    }
    // The heading between the breaks stays in the outline and the preview.
    let plan = plan_json(&vellora_md::parse("---\n\n# Title\n\nBody\n\n---\n"));
    assert!(plan["outline"].as_array().unwrap().iter().any(|o| o["text"] == "Title"), "{plan}");
    let preview = plan["blocks"][0]["preview"]["blocks"].to_string();
    assert!(preview.contains("Title") && preview.contains("Body"), "{plan}");
  }

  #[test]
  fn reference_and_image_fidelity_metadata_crosses_bridge() {
    let source = "[**bold** text][Ref] [second][Ref] ![**picture**][image]\n\n[Ref]: https://example.com/ \"title\"\n[image]: sample.png\n";
    let plan = plan_json(&vellora_md::parse(source));
    let runs = plan["blocks"][0]["runs"].as_array().unwrap();
    assert_eq!(plan["blocks"][0]["type"], "paragraph");
    assert_eq!(runs[0]["link"]["reference"]["textSource"], "**bold** text");
    assert_eq!(runs[0]["link"]["reference"]["kind"], "full");
    assert_eq!(runs[0]["link"]["reference"]["label"], "Ref");
    assert_eq!(runs[0]["link"]["reference"]["sourceId"], runs[1]["link"]["reference"]["sourceId"]);
    let next = runs.iter().find(|run| run["text"] == "second").unwrap();
    assert_ne!(runs[0]["link"]["reference"]["sourceId"], next["link"]["reference"]["sourceId"]);
    let image = runs.iter().find(|run| run["kind"] == "image").unwrap();
    assert_eq!(image["alt"], "picture");
    assert_eq!(image["altSource"], "**picture**");
    assert_eq!(image["altOriginal"], "picture");
    assert_eq!(image["reference"]["label"], "image");
  }

  #[test]
  fn plan_marks_bold_and_table_structure() {
    let plan = plan_json(&vellora_md::parse("**bold** and | a |\n\n| c | d |\n| --- | --- |\n| 1 | 2 |\n"));
    let blocks = plan["blocks"].as_array().unwrap();
    assert!(blocks.iter().any(|b| b["type"] == "table"));
    let paragraph = blocks.iter().find(|b| b["type"] == "paragraph").unwrap();
    assert_eq!(paragraph["runs"][0]["bold"], true);
  }

  #[test]
  fn plan_carries_segment_indices_and_sources() {
    let plan = plan_json(&vellora_md::parse("alpha\n\nbeta\n"));
    let blocks = plan["blocks"].as_array().unwrap();
    assert_eq!(blocks[0]["segment"], 0);
    assert_eq!(blocks[1]["segment"], 1);
    assert!(blocks[0]["source"].as_str().unwrap().contains("alpha"));
  }

  #[test]
  fn plan_carries_link_targets() {
    let plan = plan_json(&vellora_md::parse("[docs](./a.md)\n"));
    let blocks = plan["blocks"].as_array().unwrap();
    assert_eq!(blocks[0]["runs"][0]["link"]["href"], "./a.md");
  }

  #[test]
  fn outline_offsets_follow_render_order_and_normalized_utf16_positions() {
    let source = "😀 repeated\r\n\r\n# **repeated**\r\n\r\n> ## [nested][ref]\r\n\r\n[ref]: https://example.com\r\n\r\n<div><h3>HTML😀</h3><script></div><h3>hidden</h3></script><h4>last</h4></div>\r\n";
    let normalized = source.replace("\r\n", "\n");
    let plan = plan_json(&vellora_md::parse(source));
    let outline = plan["outline"].as_array().unwrap();
    assert_eq!(outline.len(), 4, "{outline:?}");
    for (index, (marker, level, title)) in
      [("# **", 1, "repeated"), ("## [", 2, "nested"), ("<h3>", 3, "HTML😀"), ("<h4>", 4, "last")]
        .iter()
        .enumerate()
    {
      let offset = normalized[..normalized.find(marker).unwrap()].encode_utf16().count();
      assert_eq!(outline[index]["level"], *level);
      assert_eq!(outline[index]["text"], *title);
      assert_eq!(outline[index]["sourceOffset"], offset);
    }
  }

  #[test]
  fn raw_plan_previews_keep_source_and_resolve_context_headings() {
    let source = "# [Heading][ref]\n\n[ref]: https://example.com\n\n<div><h2>HTML title</h2><pre><code>copy me</code></pre></div>\n";
    let plan = plan_json(&vellora_md::parse(source));
    let blocks = plan["blocks"].as_array().unwrap();
    let heading = &blocks[0];
    assert_eq!(heading["type"], "heading");
    assert_eq!(heading["source"], "# [Heading][ref]\n");
    assert_eq!(heading["runs"][0]["link"]["href"], "https://example.com");
    assert_eq!(heading["runs"][0]["link"]["reference"]["label"], "ref");
    let html =
      blocks.iter().find(|b| b["text"].as_str().is_some_and(|text| text.starts_with("<div>"))).unwrap();
    assert_eq!(html["preview"]["blocks"][0]["level"], 2);
    assert_eq!(html["preview"]["blocks"][1]["text"], "copy me");
    assert!(html["preview"]["blocks"][0].get("source").is_none());
  }

  #[test]
  fn image_resolution_rejects_traversal() {
    let path = std::ffi::CString::new("C:/notes/a.md").unwrap();
    let src = std::ffi::CString::new("../secret.png").unwrap();
    let raw = unsafe { vellora_image(path.as_ptr(), src.as_ptr()) };
    let text = unsafe { CStr::from_ptr(raw).to_string_lossy().into_owned() };
    unsafe { vellora_free(raw) };
    assert!(text.contains("UNSUPPORTED_IMAGE_SOURCE"), "{text}");
  }

  #[test]
  fn document_with_nul_bytes_round_trips_through_into_c_string() {
    let original = "before\0middle\0after\n";
    let document = vellora_md::parse(original);
    let payload = read_result(into_c_string(json!({
      "ok": true,
      "content": original,
      "plan": plan_json(&document),
    })));
    assert_eq!(payload["ok"], true, "{payload}");
    assert_eq!(payload["content"].as_str(), Some(original));
    assert_eq!(payload["plan"]["blocks"][0]["source"].as_str(), Some(original));
  }

  #[test]
  fn streamed_plan_matches_plan_json() {
    let sources = [
      "",
      "# Title\n\nplain **bold** *it* ~~del~~ `code` [link](./a.md)  \nnext\n",
      "- [x] done\n- [ ] todo\n  - nested\n\n> quote\n\n| a | b |\n|:-|-:|\n| 1 | 2 |\n",
      "<div align=\"center\">\n\n## Centered\n\n</div>\n\n<p>raw <b>html</b></p>\n\n```rust\nfn main() {}\n```\n",
      "before\0middle\0after\n",
    ];
    for source in sources {
      let document = vellora_md::parse(source);
      let mut text = String::new();
      write_plan(&document, &mut text);
      let streamed: Value = serde_json::from_str(&text).unwrap();
      assert_eq!(streamed, plan_json(&document), "{source:?}");
    }
    let reply = read_result(unsafe { vellora_plan_n(sources[1].as_ptr(), sources[1].len()) });
    assert_eq!(reply["ok"], true);
    assert_eq!(reply["plan"], plan_json(&vellora_md::parse(sources[1])));
  }

  #[test]
  fn plain_runs_omit_default_marks() {
    let plan = plan_json(&vellora_md::parse("plain **bold**\n"));
    let runs = plan["blocks"][0]["runs"].as_array().unwrap();
    assert_eq!(runs[0], json!({ "kind": "text", "text": "plain " }));
    assert_eq!(runs[1], json!({ "kind": "text", "text": "bold", "bold": true }));
  }

  #[test]
  fn guarded_catches_panic_and_returns_panic_error_json() {
    let parsed = read_result(guarded(|| panic!("simulated bridge panic")));
    assert_eq!(parsed["ok"], false);
    assert_eq!(parsed["code"], "PANIC");
    assert_eq!(parsed["message"], "native bridge failed");
  }
}

mod language_tests {
  use super::*;

  fn set(tag: Option<&str>) -> Value {
    let tag = tag.map(|tag| CString::new(tag).unwrap());
    read_result(unsafe { vellora_set_language(tag.as_ref().map_or(std::ptr::null(), |tag| tag.as_ptr())) })
  }

  fn create_in(directory: &str) -> Value {
    let directory = CString::new(directory).unwrap();
    let name = CString::new("").unwrap();
    read_result(unsafe { vellora_create_markdown(directory.as_ptr(), name.as_ptr()) })
  }

  // One test changes the process-wide language, so nothing in this binary sees
  // English unexpectedly; no other test here asserts on message text.
  #[test]
  fn set_language_switches_core_messages_and_refuses_unknown_tags() {
    let chinese = create_in("relative");
    assert_eq!(
      (chinese["code"].as_str(), chinese["message"].as_str()),
      (Some("INVALID_ARGUMENT"), Some("路径无效。"))
    );
    assert_eq!(set(Some("en-US")), json!({ "ok": true, "language": "en" }));
    let english = create_in("relative");
    assert_eq!(
      (english["code"].as_str(), english["message"].as_str()),
      (Some("INVALID_ARGUMENT"), Some("Invalid path."))
    );
    for tag in [None, Some(""), Some("ja"), Some("de-DE")] {
      let refused = set(tag);
      assert_eq!(refused["ok"], false, "{tag:?}");
      assert_eq!(refused["code"], "INVALID_ARGUMENT", "{tag:?}");
      assert_eq!(i18n::language(), i18n::Language::English, "{tag:?} must change nothing");
    }
    for tag in ["zh-TW", "zh-Hant", "zh-CN", "zh"] {
      assert_eq!(set(Some(tag)), json!({ "ok": true, "language": "zh" }), "{tag}");
    }
    assert_eq!(i18n::language(), i18n::Language::Chinese);
  }
}

mod splice_tests {
  use super::*;

  fn splice(source: &str, edits: Value) -> Value {
    let edits = CString::new(edits.to_string()).unwrap();
    read_result(unsafe { vellora_splice_text_n(source.as_ptr(), source.len(), edits.as_ptr()) })
  }

  #[test]
  fn splice_is_pure_repeatable_and_uses_the_explicit_draft() {
    let edits = json!([{"index": 0, "markdown": "new\n\nextra"}]);
    let first = splice("old\n\ntail\n", edits.clone());
    assert_eq!(first["ok"], true);
    assert_eq!(first["content"], "new\n\nextra\n\ntail\n");
    assert_eq!(first, splice("old\n\ntail\n", edits));
    assert_eq!(
      plan_json(&vellora_md::parse(first["content"].as_str().unwrap()))["blocks"].as_array().unwrap().len(),
      3
    );
    let second = splice(first["content"].as_str().unwrap(), json!([{"index":2,"markdown":"TAIL"}]));
    assert_eq!(second["content"], "new\n\nextra\n\nTAIL\n");
  }

  #[test]
  fn malformed_partial_duplicate_and_stale_batches_fail() {
    for edits in [
      json!({}),
      json!([{}]),
      json!([{"index":0}]),
      json!([{"index":-1,"markdown":"x"}]),
      json!([{"index":0.5,"markdown":"x"}]),
      json!([{"index":0,"markdown":null}]),
      json!([{"index":0,"markdown":"x"},{"index":9,"markdown":"y"}]),
      json!([{"index":0,"markdown":"x"},{"index":0,"markdown":"y"}]),
    ] {
      let result = splice("original\n", edits);
      assert_eq!(result["ok"], false, "{result}");
      assert_eq!(result["code"], "BAD_EDITS");
    }
    assert_eq!(splice("original\n", json!([]))["content"], "original\n");
  }

  #[test]
  fn empty_edits_and_source_spelling_are_byte_exact() {
    for source in
      ["", "\n\n", "\r\na\r\n\r\nb\n", "[ref]: https://example.com\r\n", "<script>alert(1)</script>\n"]
    {
      assert_eq!(splice(source, json!([]))["content"], source);
    }
    assert_eq!(splice("only\n", json!([{"index":0,"markdown":""}]))["content"], "");
    assert_eq!(splice("a\n", json!([{"index":0,"markdown":"a\n"}]))["content"], "a\n");
  }
}

mod session_splice_tests {
  use super::*;

  /// Tests in this module open documents, which switches the one global
  /// session; run them one at a time so a save never sees another's file.
  static SESSION: std::sync::Mutex<()> = std::sync::Mutex::new(());

  #[test]
  fn source_draft_splice_save_reopen_uses_current_bytes() {
    let _session = SESSION.lock().unwrap_or_else(|poisoned| poisoned.into_inner());
    let path = unique_temp_path("vellora-splice-test").with_extension("md");
    std::fs::write(&path, "original\n\ntail\n").unwrap();
    let cpath = CString::new(path.to_str().unwrap()).unwrap();
    let opened = read_result(unsafe { vellora_open(cpath.as_ptr()) });
    assert_eq!(opened["ok"], true);
    let cpath = CString::new(opened["document"]["path"].as_str().unwrap()).unwrap();
    let draft = "source first\r\n\r\ninserted\r\n\r\nsource tail\n";
    let result = splice_json_impl(draft, r#"[{"index":1,"markdown":"edited"}]"#);
    let expected = "source first\r\n\r\nedited\r\n\r\nsource tail\n";
    assert_eq!(result["content"], expected);
    let empty = CString::new("").unwrap();
    let saved = read_result(unsafe {
      vellora_save_n(cpath.as_ptr(), expected.as_ptr(), expected.len(), empty.as_ptr())
    });
    assert_eq!(saved["ok"], true, "{saved}");
    assert_eq!(std::fs::read_to_string(&path).unwrap(), expected);
    let reopened = read_result(unsafe { vellora_open(cpath.as_ptr()) });
    assert_eq!(reopened["document"]["content"], expected);
    assert_eq!(reopened["plan"], plan_json(&vellora_md::parse(expected)));
    // U+0000 is document content: the length-delimited save must keep every byte after it.
    let with_nul = "before\0after\n\ntail\n";
    let saved = read_result(unsafe {
      vellora_save_n(cpath.as_ptr(), with_nul.as_ptr(), with_nul.len(), empty.as_ptr())
    });
    assert_eq!(saved["ok"], true, "{saved}");
    assert_eq!(std::fs::read(&path).unwrap(), with_nul.as_bytes());
    let linked = path.with_extension("linked.md");
    std::fs::write(&linked, "linked\r\n\r\nbody\r\n").unwrap();
    let href = CString::new(linked.file_name().unwrap().to_str().unwrap()).unwrap();
    let followed = read_result(unsafe { vellora_open_link(cpath.as_ptr(), href.as_ptr()) });
    assert_eq!(followed["ok"], true, "{followed}");
    assert_eq!(followed["lineEnding"], "\r\n");
    assert_eq!(followed["document"]["content"], "linked\r\n\r\nbody\r\n");
    std::fs::remove_file(&linked).unwrap();
    std::fs::remove_file(&path).unwrap();
  }

  #[test]
  fn deeply_nested_document_opens_plans_and_saves_on_a_one_megabyte_stack() {
    let _session = SESSION.lock().unwrap_or_else(|poisoned| poisoned.into_inner());
    let path = unique_temp_path("vellora-deep-test").with_extension("md");
    let source = format!("{} x\n\n{}- a\n\ntail\n", ">".repeat(2000), "> - ".repeat(1000));
    std::fs::write(&path, &source).unwrap();
    let worker_path = path.clone();
    let worker_source = source.clone();
    // The Qt shell opens and plans documents on pool threads whose stack is
    // 1 MiB on Windows; a stack overflow there aborts the whole application.
    std::thread::Builder::new()
      .stack_size(1024 * 1024)
      .spawn(move || {
        let path = worker_path;
        let source = worker_source;
        let cpath = CString::new(path.to_str().unwrap()).unwrap();
        let opened = read_result(unsafe { vellora_open(cpath.as_ptr()) });
        assert_eq!(opened["ok"], true, "{opened}");
        assert_eq!(opened["document"]["content"], source.as_str());
        let blocks = opened["plan"]["blocks"].as_array().unwrap();
        assert_eq!(blocks[0]["type"], "raw");
        assert_eq!(blocks[1]["type"], "raw");
        let shown: String = blocks.iter().map(|block| block["source"].as_str().unwrap()).collect();
        assert_eq!(shown, source);

        let planned = read_result(unsafe { vellora_plan_n(source.as_ptr(), source.len()) });
        assert_eq!(planned["plan"], opened["plan"]);
        let edits = CString::new(r#"[{"index":2,"markdown":"TAIL"}]"#).unwrap();
        let spliced =
          read_result(unsafe { vellora_splice_text_n(source.as_ptr(), source.len(), edits.as_ptr()) });
        let edited = spliced["content"].as_str().unwrap();
        assert_eq!(edited, source.replace("tail", "TAIL"));
        let _ = relative_targets(&source);

        let cpath = CString::new(opened["document"]["path"].as_str().unwrap()).unwrap();
        let empty = CString::new("").unwrap();
        let saved = read_result(unsafe {
          vellora_save_n(cpath.as_ptr(), source.as_ptr(), source.len(), empty.as_ptr())
        });
        assert_eq!(saved["ok"], true, "{saved}");
        assert_eq!(std::fs::read(&path).unwrap(), source.as_bytes());
      })
      .unwrap()
      .join()
      .expect("deeply nested document must not overflow a 1 MiB stack");
    std::fs::remove_file(&path).unwrap();
  }
}

mod image_read_tests {
  use super::*;

  fn read_raw(path: Option<&str>, src: Option<&str>) -> (Value, Vec<u8>) {
    let path_c = path.map(|p| CString::new(p).unwrap());
    let src_c = src.map(|s| CString::new(s).unwrap());
    let mut data: *mut u8 = std::ptr::null_mut();
    let mut len: usize = 0;
    let status = read_result(unsafe {
      vellora_image_read(
        path_c.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()),
        src_c.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()),
        &mut data,
        &mut len,
      )
    });
    let bytes = if data.is_null() || len == 0 {
      assert!(data.is_null() && len == 0);
      Vec::new()
    } else {
      unsafe { std::slice::from_raw_parts(data, len) }.to_vec()
    };
    unsafe { vellora_free_bytes(data, len) };
    (status, bytes)
  }

  #[test]
  fn image_read_returns_raw_bytes_without_path_and_revalidates_each_request() {
    let root = unique_temp_path("vellora-image-read");
    std::fs::create_dir(&root).unwrap();
    let doc = root.join("doc.md");
    let image = root.join("pic.gif");
    std::fs::write(&doc, "# doc").unwrap();
    std::fs::write(&image, b"GIF89a").unwrap();

    let (first, bytes) = read_raw(Some(doc.to_str().unwrap()), Some("pic.gif"));
    assert_eq!(first["ok"], true, "{first}");
    assert_eq!(first["mime"], "image/gif");
    assert!(first.get("path").is_none());
    assert!(first.get("dataUrl").is_none());
    assert_eq!(bytes, b"GIF89a");

    std::fs::File::create(&image)
      .unwrap()
      .set_len(image_access::DEFAULT_MAX_MARKDOWN_IMAGE_BYTES + 1)
      .unwrap();
    let (oversized, empty) = read_raw(Some(doc.to_str().unwrap()), Some("pic.gif"));
    assert_eq!(oversized["code"], "IMAGE_TOO_LARGE");
    assert!(empty.is_empty());

    assert_eq!(
      read_raw(Some(doc.to_str().unwrap()), Some("../pic.gif")).0["code"],
      "UNSUPPORTED_IMAGE_SOURCE"
    );
    assert_eq!(
      read_raw(Some(doc.to_str().unwrap()), Some("https://example.com/pic.gif")).0["code"],
      "UNSUPPORTED_IMAGE_SOURCE"
    );

    std::fs::remove_file(&image).unwrap();
    assert_eq!(read_raw(Some(doc.to_str().unwrap()), Some("pic.gif")).0["code"], "IMAGE_NOT_FOUND");

    // Null pointer guards
    assert_eq!(read_raw(None, Some("pic.gif")).0["code"], "INVALID_ARGUMENT");
    assert_eq!(read_raw(Some(doc.to_str().unwrap()), None).0["code"], "INVALID_ARGUMENT");
    let cdoc = CString::new(doc.to_str().unwrap()).unwrap();
    let csrc = CString::new("pic.gif").unwrap();
    let mut len = 99usize;
    let err_null_data = read_result(unsafe {
      vellora_image_read(cdoc.as_ptr(), csrc.as_ptr(), std::ptr::null_mut(), &mut len)
    });
    assert_eq!(len, 0);
    assert_eq!(err_null_data["code"], "INVALID_ARGUMENT");

    std::fs::remove_file(&doc).unwrap();
    std::fs::remove_dir(&root).unwrap();
  }

  #[test]
  fn image_stat_reports_size_and_mtime_without_path() {
    let root = unique_temp_path("vellora-image-stat");
    std::fs::create_dir(&root).unwrap();
    let doc = root.join("doc.md");
    let image = root.join("pic.png");
    std::fs::write(&doc, "# doc").unwrap();
    std::fs::write(&image, b"123456").unwrap();

    let stat_call = |src: &str| -> Value {
      let cdoc = CString::new(doc.to_str().unwrap()).unwrap();
      let csrc = CString::new(src).unwrap();
      read_result(unsafe { vellora_image_stat(cdoc.as_ptr(), csrc.as_ptr()) })
    };

    let first = stat_call("pic.png");
    assert_eq!(first["ok"], true, "{first}");
    assert_eq!(first["size"], 6);
    assert!(!first["modifiedAt"].as_str().unwrap().is_empty());
    assert!(first.get("path").is_none());

    std::fs::write(&image, b"123456789").unwrap();
    let second = stat_call("pic.png");
    assert_eq!(second["ok"], true);
    assert_eq!(second["size"], 9);

    assert_eq!(stat_call("../pic.png")["code"], "UNSUPPORTED_IMAGE_SOURCE");
    std::fs::remove_file(&image).unwrap();
    assert_eq!(stat_call("pic.png")["code"], "IMAGE_NOT_FOUND");
    std::fs::remove_file(&doc).unwrap();
    std::fs::remove_dir(&root).unwrap();
  }
}

mod length_delimited_tests {
  use super::*;

  #[test]
  fn length_delimited_text_keeps_nul_and_rejects_invalid_utf8() {
    let text = "a\0b\n";
    assert_eq!(unsafe { from_c_len(text.as_ptr(), text.len()) }.unwrap(), text);
    assert_eq!(unsafe { from_c_len(std::ptr::null(), 0) }.unwrap(), "");
    assert!(unsafe { from_c_len(std::ptr::null(), 3) }.is_err());
    let invalid = [b'a', 0xff];
    let error = unsafe { from_c_len(invalid.as_ptr(), invalid.len()) }.unwrap_err();
    assert_eq!(error["code"], "INVALID_ARGUMENT");
  }

  #[test]
  fn nul_terminated_arguments_refuse_invalid_utf8_instead_of_replacing_it() {
    let text = CString::new("caf\u{e9}").unwrap();
    assert_eq!(unsafe { from_c(text.as_ptr()) }.unwrap(), "caf\u{e9}");
    assert_eq!(unsafe { from_c(std::ptr::null()) }.unwrap(), "");
    // Latin-1 "café": lossy conversion used to turn it into "caf\u{fffd}".
    let invalid = CString::new(vec![b'c', b'a', b'f', 0xe9]).unwrap();
    assert_eq!(unsafe { from_c(invalid.as_ptr()) }.unwrap_err()["code"], "INVALID_ARGUMENT");
    // Every bridge call answers with that error and does nothing.
    let opened = read_result(unsafe { vellora_open(invalid.as_ptr()) });
    assert_eq!(opened["code"], "INVALID_ARGUMENT", "{opened}");
  }

  #[test]
  fn plan_and_splice_see_text_after_nul() {
    let text = "first\0tail\n\nsecond\n";
    let plan = read_result(unsafe { vellora_plan_n(text.as_ptr(), text.len()) });
    assert_eq!(plan["ok"], true, "{plan}");
    let sources: String = plan["plan"]["blocks"]
      .as_array()
      .unwrap()
      .iter()
      .map(|block| block["source"].as_str().unwrap_or_default())
      .collect();
    assert_eq!(sources, text);

    let edits = CString::new(r#"[{"index":1,"markdown":"changed"}]"#).unwrap();
    let spliced = read_result(unsafe { vellora_splice_text_n(text.as_ptr(), text.len(), edits.as_ptr()) });
    assert_eq!(spliced["ok"], true, "{spliced}");
    assert_eq!(spliced["content"], "first\0tail\n\nchanged\n");
  }

  #[test]
  fn wiki_scan_lists_links_with_context_and_headings() {
    let source = "# Top\n\nA long line before the link text here [[笔记#标题|别名]] and after.\n\n`[[no]]`\n";
    let reply = wiki_scan_json(source);
    let links = reply["links"].as_array().unwrap();
    assert_eq!(links.len(), 1);
    let link = &links[0];
    assert_eq!(link["note"], "笔记");
    assert_eq!(link["heading"], "标题");
    assert_eq!(link["alias"], "别名");
    assert_eq!(link["display"], "别名");
    assert_eq!(link["line"], 2);
    let context: Vec<u16> = link["context"].as_str().unwrap().encode_utf16().collect();
    let start = link["contextStart"].as_u64().unwrap() as usize;
    let length = link["contextLength"].as_u64().unwrap() as usize;
    assert_eq!(String::from_utf16(&context[start..start + length]).unwrap(), "[[笔记#标题|别名]]");
    assert!(link["context"].as_str().unwrap().starts_with('…'));
    assert_eq!(reply["headings"], json!(["Top"]));
  }

  #[test]
  fn wiki_rewrite_changes_only_links_that_still_name_the_note() {
    let source = "[[Old]] [[old|x]] [[other]]\n";
    let ids: Vec<u64> =
      wiki_scan_json(source)["links"].as_array().unwrap().iter().map(|l| l["id"].as_u64().unwrap()).collect();
    let edits = json!([
      {"id": ids[0], "note": "old", "target": "New"},
      {"id": ids[1], "note": "old", "target": "New"},
      {"id": ids[2], "note": "old", "target": "New"},
    ])
    .to_string();
    let reply = read_result(unsafe {
      vellora_wiki_rewrite_n(source.as_ptr(), source.len(), CString::new(edits).unwrap().as_ptr())
    });
    assert_eq!(reply["content"], "[[New]] [[New|x]] [[other]]\n");
    assert_eq!(reply["changed"], 2);
  }

  #[test]
  fn wiki_rewrite_file_reports_read_only_files_and_leaves_them() {
    let dir = unique_temp_path("vellora-wiki");
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("a.md");
    std::fs::write(&path, "[[old]]\n").unwrap();
    let cpath = CString::new(path.to_str().unwrap()).unwrap();
    let scanned = read_result(unsafe { vellora_wiki_read(cpath.as_ptr()) });
    let id = scanned["links"][0]["id"].as_u64().unwrap();
    let edits = CString::new(json!([{"id": id, "note": "old", "target": "new"}]).to_string()).unwrap();
    let mut permissions = std::fs::metadata(&path).unwrap().permissions();
    permissions.set_readonly(true);
    std::fs::set_permissions(&path, permissions.clone()).unwrap();
    let refused = read_result(unsafe { vellora_wiki_rewrite_file(cpath.as_ptr(), edits.as_ptr()) });
    assert_eq!(refused["ok"], false);
    assert_eq!(refused["code"], "READ_ONLY");
    #[allow(clippy::permissions_set_readonly_false)]
    permissions.set_readonly(false);
    std::fs::set_permissions(&path, permissions).unwrap();
    assert_eq!(std::fs::read_to_string(&path).unwrap(), "[[old]]\n");
    let done = read_result(unsafe { vellora_wiki_rewrite_file(cpath.as_ptr(), edits.as_ptr()) });
    assert_eq!(done["changed"], 1);
    assert_eq!(std::fs::read_to_string(&path).unwrap(), "[[new]]\n");
    let listed =
      read_result(unsafe { vellora_wiki_list(CString::new(dir.to_str().unwrap()).unwrap().as_ptr()) });
    assert_eq!(listed["files"].as_array().unwrap().len(), 1);
    std::fs::remove_dir_all(&dir).ok();
  }

  fn c(text: &str) -> CString {
    CString::new(text).unwrap()
  }

  fn link_at(reply: &Value, index: usize) -> (u64, u64, String, String) {
    let link = &reply["links"][index];
    let context: Vec<u16> = link["context"].as_str().unwrap().encode_utf16().collect();
    let start = link["contextStart"].as_u64().unwrap() as usize;
    let length = link["contextLength"].as_u64().unwrap() as usize;
    (
      link["line"].as_u64().unwrap(),
      link["column"].as_u64().unwrap(),
      String::from_utf16(&context[start..start + length]).unwrap(),
      link["context"].as_str().unwrap().to_string(),
    )
  }

  #[test]
  fn wiki_scan_offsets_follow_cr_crlf_lf_and_a_leading_bom() {
    let reply = wiki_scan_json("a\rbb [[x]] c\r\nd [[y]]\ne\r[[z]]");
    assert_eq!(link_at(&reply, 0), (1, 3, "[[x]]".into(), "bb [[x]] c".into()));
    assert_eq!(link_at(&reply, 1), (2, 2, "[[y]]".into(), "d [[y]]".into()));
    assert_eq!(link_at(&reply, 2), (4, 0, "[[z]]".into(), "[[z]]".into()));
    let reply = wiki_scan_json("\u{feff}ab [[x]]\rnext");
    assert_eq!(link_at(&reply, 0), (0, 3, "[[x]]".into(), "ab [[x]]".into()));
    let reply = wiki_scan_json("\u{feff}[[x]] tail");
    assert_eq!(link_at(&reply, 0), (0, 0, "[[x]]".into(), "[[x]] tail".into()));
  }

  #[test]
  fn wiki_scan_context_is_cut_by_characters_and_headings_show_link_text() {
    let line = format!("{}[[n]]{}", "前".repeat(40), "后".repeat(70));
    let reply = wiki_scan_json(&format!("# Go to [[n|N]]\n\n{line}\n"));
    let (_, column, link, context) = link_at(&reply, 1);
    assert_eq!(column, 40);
    assert_eq!(link, "[[n]]");
    assert_eq!(context, format!("…{}[[n]]{}…", "前".repeat(30), "后".repeat(60)));
    assert_eq!(reply["headings"], json!(["Go to N"]));
    // Exactly 30 before and 60 after is not cut.
    let line = format!("{}[[n]]{}", "前".repeat(30), "后".repeat(60));
    assert_eq!(link_at(&wiki_scan_json(&line), 0).3, line);
  }

  fn temp_note(name: &str, text: &str) -> (std::path::PathBuf, std::path::PathBuf) {
    let dir = unique_temp_path("vellora-wiki");
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join(name);
    std::fs::write(&path, text).unwrap();
    (dir, path)
  }

  fn ids_of(path: &std::path::Path) -> Vec<u64> {
    let scanned = read_result(unsafe { vellora_wiki_read(c(path.to_str().unwrap()).as_ptr()) });
    scanned["links"].as_array().unwrap().iter().map(|l| l["id"].as_u64().unwrap()).collect()
  }

  #[test]
  fn wiki_rewrite_file_refuses_stale_ids_and_writes_nothing() {
    let (dir, path) = temp_note("a.md", "[[old]] and [[old|x]]\n");
    let ids = ids_of(&path);
    let file = path.to_str().unwrap();
    let state = SessionState::default();
    // The file changed since it was scanned: the second id is gone.
    std::fs::write(&path, "[[old]]\n").unwrap();
    let edits = json!([
      {"id": ids[0], "note": "old", "target": "new"},
      {"id": ids[1], "note": "old", "target": "new"},
    ])
    .to_string();
    let reply = wiki_rewrite_file_in(&state, file, &edits);
    assert_eq!(
      (reply["ok"].clone(), reply["code"].clone(), reply["skipped"].clone()),
      (json!(false), json!("FILE_CHANGED"), json!(1))
    );
    assert_eq!(std::fs::read_to_string(&path).unwrap(), "[[old]]\n");
    // A link that names another note now is stale too.
    std::fs::write(&path, "[[other]] and [[old|x]]\n").unwrap();
    let reply = wiki_rewrite_file_in(&state, file, &edits);
    assert_eq!(reply["code"], "FILE_CHANGED");
    assert_eq!(std::fs::read_to_string(&path).unwrap(), "[[other]] and [[old|x]]\n");
    // Duplicate ids and empty notes are refused before anything is read.
    std::fs::write(&path, "[[old]] and [[old|x]]\n").unwrap();
    let duplicate = json!([
      {"id": ids[0], "note": "old", "target": "new"},
      {"id": ids[0], "note": "old", "target": "new2"},
    ])
    .to_string();
    assert_eq!(wiki_rewrite_file_in(&state, file, &duplicate)["code"], "INVALID_ARGUMENT");
    let empty = json!([{"id": ids[0], "note": " ", "target": "new"}]).to_string();
    assert_eq!(wiki_rewrite_file_in(&state, file, &empty)["code"], "INVALID_ARGUMENT");
    // A target that cannot be a link is refused as a whole.
    let broken =
      json!([{"id": ids[0], "note": "old", "target": "$x$"}, {"id": ids[1], "note": "old", "target": "ok"}])
        .to_string();
    let reply = wiki_rewrite_file_in(&state, file, &broken);
    assert_eq!((reply["code"].clone(), reply["rejected"].clone()), (json!("INVALID_NAME"), json!(1)));
    assert_eq!(std::fs::read_to_string(&path).unwrap(), "[[old]] and [[old|x]]\n");
    // Matching edits are written, and the reply names the canonical path.
    let reply = wiki_rewrite_file_in(&state, file, &edits);
    assert_eq!(
      (reply["ok"].clone(), reply["changed"].clone(), reply["skipped"].clone()),
      (json!(true), json!(2), json!(0))
    );
    assert_eq!(
      std::path::PathBuf::from(reply["path"].as_str().unwrap()),
      std::fs::canonicalize(&path).unwrap()
    );
    assert_eq!(std::fs::read_to_string(&path).unwrap(), "[[new]] and [[new|x]]\n");
    // Nothing asked to change: ok without a write.
    let same = json!([{"id": ids[0], "note": "new", "target": "new"}]).to_string();
    assert_eq!(wiki_rewrite_file_in(&state, file, &same)["changed"], 0);
    std::fs::remove_dir_all(&dir).ok();
  }

  #[test]
  fn wiki_edit_notes_match_across_slashes_and_case() {
    let source = "[[Dir\\Ünïcode]] [[ΟΔΟΣ]] [[a/b]]\n";
    let ids: Vec<u64> =
      wiki_scan_json(source)["links"].as_array().unwrap().iter().map(|l| l["id"].as_u64().unwrap()).collect();
    let edits = json!([
      {"id": ids[0], "note": "dir/ünïcode", "target": "x"},
      {"id": ids[1], "note": "οδος", "target": "y"},
      {"id": ids[2], "note": "A\\B", "target": "z"},
    ])
    .to_string();
    let reply =
      read_result(unsafe { vellora_wiki_rewrite_n(source.as_ptr(), source.len(), c(&edits).as_ptr()) });
    assert_eq!(reply["content"], "[[x]] [[y]] [[z]]\n", "{reply}");
    assert_eq!((reply["changed"].clone(), reply["skipped"].clone()), (json!(3), json!(0)));
    assert_eq!(note_key("ΟΔΟΣ"), note_key("οδος"));
    assert_eq!(note_key("ΟΔΟΣ"), note_key("οδοσ"));
  }

  #[test]
  fn wiki_rewrite_file_never_writes_the_open_document() {
    let (dir, path) = temp_note("open.md", "[[old]]\n");
    let ids = ids_of(&path);
    let state = SessionState::default();
    std::fs::create_dir_all(dir.join("sub")).unwrap();
    // The session holds another spelling of the same file.
    *session::lock_mutex(&state.current_document) = Some(dir.join("sub").join("..").join("open.md"));
    let edits = json!([{"id": ids[0], "note": "old", "target": "new"}]).to_string();
    let reply = wiki_rewrite_file_in(&state, path.to_str().unwrap(), &edits);
    assert_eq!(reply["code"], "DOCUMENT_OPEN", "{reply}");
    assert_eq!(std::fs::read_to_string(&path).unwrap(), "[[old]]\n");
    *session::lock_mutex(&state.current_document) = Some(dir.join("elsewhere.md"));
    assert_eq!(wiki_rewrite_file_in(&state, path.to_str().unwrap(), &edits)["changed"], 1);
    std::fs::remove_dir_all(&dir).ok();
  }

  #[test]
  fn wiki_rewrite_file_never_writes_a_background_tab_with_unsaved_changes() {
    let (dir, path) = temp_note("parked.md", "[[old]]\n");
    let ids = ids_of(&path);
    let state = SessionState::default();
    std::fs::create_dir_all(dir.join("sub")).unwrap();
    let edits = json!([{"id": ids[0], "note": "old", "target": "new"}]).to_string();
    // Opened under another spelling, then parked by leaving its tab with a draft.
    let alias = dir.join("sub").join("..").join("parked.md");
    let opened = vellora_core::file_access::read_markdown_file(alias.to_str().unwrap());
    session::remember_opened(&state, &opened);
    let held = match &opened {
      vellora_core::CommandResult::Ok { data, .. } => data.document.path.clone(),
      _ => panic!("open failed"),
    };
    assert!(matches!(
      session::park_document_session(&state, &held, true),
      vellora_core::CommandResult::Ok { .. }
    ));
    let reply = wiki_rewrite_file_in(&state, path.to_str().unwrap(), &edits);
    assert_eq!(reply["code"], "DOCUMENT_UNSAVED", "{reply}");
    assert_eq!(std::fs::read_to_string(&path).unwrap(), "[[old]]\n");
    // The same tab without unsaved changes: its file is rewritten.
    assert!(matches!(
      session::activate_document_session(&state, &held),
      vellora_core::CommandResult::Ok { .. }
    ));
    assert!(matches!(
      session::park_document_session(&state, &held, false),
      vellora_core::CommandResult::Ok { .. }
    ));
    assert_eq!(wiki_rewrite_file_in(&state, path.to_str().unwrap(), &edits)["changed"], 1);
    std::fs::remove_dir_all(&dir).ok();
  }

  #[cfg(unix)]
  #[test]
  fn wiki_rewrite_file_keeps_a_linked_note_a_link() {
    let (dir, real) = temp_note("real.md", "[[old]]\n");
    let link = dir.join("link.md");
    std::os::unix::fs::symlink(&real, &link).unwrap();
    let ids = ids_of(&link);
    let edits = json!([{"id": ids[0], "note": "old", "target": "new"}]).to_string();
    let reply = wiki_rewrite_file_in(&SessionState::default(), link.to_str().unwrap(), &edits);
    assert_eq!(reply["changed"], 1, "{reply}");
    assert!(std::fs::symlink_metadata(&link).unwrap().file_type().is_symlink());
    assert_eq!(std::fs::read_to_string(&real).unwrap(), "[[new]]\n");
    std::fs::remove_dir_all(&dir).ok();
  }

  #[test]
  fn wiki_c_abi_refuses_null_and_non_utf8_arguments() {
    let null = std::ptr::null();
    let edits = c("[]");
    let path = c("x.md");
    let bad = CString::new(vec![b'a', 0xff, b'.', b'm', b'd']).unwrap();
    for reply in [
      read_result(unsafe { vellora_wiki_rewrite_file(null, edits.as_ptr()) }),
      read_result(unsafe { vellora_wiki_rewrite_file(path.as_ptr(), null) }),
      read_result(unsafe { vellora_wiki_rewrite_file(bad.as_ptr(), edits.as_ptr()) }),
      read_result(unsafe { vellora_wiki_rewrite_file(path.as_ptr(), bad.as_ptr()) }),
      read_result(unsafe { vellora_wiki_read(null) }),
      read_result(unsafe { vellora_wiki_read(bad.as_ptr()) }),
      read_result(unsafe { vellora_wiki_list(null) }),
      read_result(unsafe { vellora_wiki_list(bad.as_ptr()) }),
      read_result(unsafe { vellora_inspect_rename(null, path.as_ptr()) }),
      read_result(unsafe { vellora_inspect_rename(bad.as_ptr(), path.as_ptr()) }),
      read_result(unsafe { vellora_inspect_rename(path.as_ptr(), bad.as_ptr()) }),
      read_result(unsafe { vellora_wiki_scan_n(std::ptr::null(), 3) }),
      read_result(unsafe { vellora_wiki_scan_n([0xffu8, 0xfe].as_ptr(), 2) }),
      read_result(unsafe { vellora_wiki_rewrite_n(b"[[a]]".as_ptr(), 5, null) }),
      read_result(unsafe { vellora_wiki_rewrite_n([0xffu8].as_ptr(), 1, edits.as_ptr()) }),
    ] {
      assert_eq!(
        (reply["ok"].clone(), reply["code"].clone()),
        (json!(false), json!("INVALID_ARGUMENT")),
        "{reply}"
      );
    }
    // Null text with length 0 is an empty document.
    let empty = read_result(unsafe { vellora_wiki_scan_n(std::ptr::null(), 0) });
    assert_eq!((empty["ok"].clone(), empty["links"].clone()), (json!(true), json!([])));
  }

  #[test]
  fn wiki_read_and_list_refuse_oversized_and_hidden_notes() {
    let (dir, path) = temp_note("a.md", "[[x]]\n");
    std::fs::write(dir.join(".vellora-save-backup-1.md"), "[[x]]\n").unwrap();
    let big = dir.join("big.md");
    std::fs::File::create(&big).unwrap().set_len(vellora_core::wiki_folder::MAX_TEXT_FILE_BYTES + 1).unwrap();
    let read = read_result(unsafe { vellora_wiki_read(c(big.to_str().unwrap()).as_ptr()) });
    assert_eq!(read["code"], "FILE_TOO_LARGE");
    let listed = read_result(unsafe { vellora_wiki_list(c(dir.to_str().unwrap()).as_ptr()) });
    let names: Vec<String> = listed["files"]
      .as_array()
      .unwrap()
      .iter()
      .map(|f| {
        std::path::Path::new(f["path"].as_str().unwrap()).file_name().unwrap().to_string_lossy().into_owned()
      })
      .collect();
    assert_eq!(names, ["a.md", "big.md"]);
    assert_eq!(read_result(unsafe { vellora_wiki_read(c(path.to_str().unwrap()).as_ptr()) })["ok"], true);
    std::fs::remove_dir_all(&dir).ok();
  }

  #[test]
  fn wiki_read_lists_links_and_headings_are_read_on_request() {
    let (dir, path) = temp_note("a.md", "# Top\n\nsee [[b#Part]]\n\n## Second\n");
    let p = c(path.to_str().unwrap());
    let read = read_result(unsafe { vellora_wiki_read(p.as_ptr()) });
    assert_eq!(read["ok"], true, "{read}");
    assert_eq!(read["links"][0]["note"], "b");
    assert_eq!(read["links"][0]["heading"], "Part");
    // The index reads every note; headings are fetched for one note at a time.
    assert!(read.get("headings").is_none(), "{read}");
    let headings = read_result(unsafe { vellora_wiki_headings(p.as_ptr()) });
    assert_eq!(headings["headings"], json!(["Top", "Second"]), "{headings}");
    assert_eq!(headings["path"], read["path"]);
    std::fs::write(&path, "# Only a heading\n").unwrap();
    assert_eq!(read_result(unsafe { vellora_wiki_read(p.as_ptr()) })["links"], json!([]));
    assert_eq!(
      read_result(unsafe { vellora_wiki_headings(p.as_ptr()) })["headings"],
      json!(["Only a heading"])
    );
    assert_eq!(read_result(unsafe { vellora_wiki_headings(std::ptr::null()) })["ok"], false);
    std::fs::remove_dir_all(&dir).ok();
  }

  #[test]
  fn inspect_rename_reports_canonical_paths_and_changes_nothing() {
    let (dir, path) = temp_note("a.md", "x");
    std::fs::write(dir.join("b.md"), "y").unwrap();
    let canonical = std::fs::canonicalize(&dir).unwrap();
    let reply =
      read_result(unsafe { vellora_inspect_rename(c(path.to_str().unwrap()).as_ptr(), c("c.md").as_ptr()) });
    assert_eq!(reply["ok"], true, "{reply}");
    assert_eq!(std::path::PathBuf::from(reply["path"].as_str().unwrap()), canonical.join("a.md"));
    assert_eq!(std::path::PathBuf::from(reply["target"].as_str().unwrap()), canonical.join("c.md"));
    assert_eq!(std::path::PathBuf::from(reply["parent"].as_str().unwrap()), canonical);
    assert_eq!(reply["isDir"], false);
    for (name, code) in [("b.md", "TARGET_EXISTS"), ("a|b.md", "INVALID_NAME"), ("", "INVALID_NAME")] {
      let reply =
        read_result(unsafe { vellora_inspect_rename(c(path.to_str().unwrap()).as_ptr(), c(name).as_ptr()) });
      assert_eq!(reply["code"], code, "{name}: {reply}");
    }
    let gone = read_result(unsafe {
      vellora_inspect_rename(c(dir.join("gone.md").to_str().unwrap()).as_ptr(), c("x.md").as_ptr())
    });
    assert_eq!(gone["code"], "NOT_FOUND");
    assert!(path.exists() && !dir.join("c.md").exists());
    std::fs::remove_dir_all(&dir).ok();
  }

  #[test]
  fn relative_targets_list_each_local_link_and_image_once() {
    let source = [
      "![a](img/a.png) [doc](../other.md) [again](../other.md)",
      "[web](https://example.com) [top](#top) ![drive](C:/p.png) ![root](/r.png)",
      "[mail](mailto:a@b.c)",
      "> - [deep](notes/deep.md \"title\")",
      "| x |\n|---|\n| ![t](t.png) |",
      "<img src=\"html.png\" alt=\"x\">",
      "[ref]",
      "[ref]: refs/r.md\n",
    ]
    .join("\n\n");
    let mut found = super::relative_targets(&source);
    found.sort();
    assert_eq!(found, ["../other.md", "html.png", "img/a.png", "notes/deep.md", "refs/r.md", "t.png"]);
    assert!(super::relative_targets("# Title\n\n[web](https://example.com)\n").is_empty());
  }
}
