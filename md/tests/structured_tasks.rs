use vellora_md::{parse, Block};

#[test]
fn task_markers_align_with_mixed_items_and_preserve_original_bytes() {
  let source = "\r\n- [ ] todo\r\n- [x] done\r\n- [X] upper\r\n- ordinary\r\n\r\nTail\r\n";
  let doc = parse(source);
  let Block::List(list) = &doc.segments[0].block else {
    panic!("structured list");
  };
  assert_eq!(list.tasks, vec![Some(false), Some(true), Some(true), None]);
  assert_eq!(list.tasks.len(), list.items.len());
  let joined: String = doc.segments.iter().map(|s| s.source.as_str()).collect();
  assert_eq!(joined, source);
  let plain = doc.plain_text();
  for text in ["todo", "done", "upper", "ordinary", "Tail"] {
    assert!(plain.contains(text));
  }
  assert!(!plain.contains("[x]"));
}

#[test]
fn unsupported_task_children_remain_verbatim_raw_and_references_stay_structured() {
  let raw_source = "- [ ] <span>HTML</span>\n";
  let raw_doc = parse(raw_source);
  assert!(matches!(raw_doc.segments[0].block, Block::RawSource(_)));
  assert_eq!(raw_doc.segments[0].source, raw_source);

  let ref_source = "- [x] [reference][id]\n\n[id]: https://example.com\n";
  let ref_doc = parse(ref_source);
  assert!(matches!(ref_doc.segments[0].block, Block::List(_)));
  assert_eq!(ref_doc.segments.iter().map(|s| s.source.as_str()).collect::<String>(), ref_source);

  for body in [
    "**bold** `code` end",
    "**nested *marks***",
    "**a*b***",
    "***a*b**",
    "**a***b*",
    "*a***b**",
    "~~a**b**~~",
    "[link](https://example.com) text",
  ] {
    let source = format!("- [ ] {body}\n");
    let doc = parse(&source);
    assert!(!doc.plain_text().trim().is_empty(), "{source}");
  }
}
