use vellora_md::{parse, Block, Inline};

#[test]
fn image_alt_and_reference_metadata_parse_with_exact_source() {
  for (source, expected) in [
    ("before ![plain **bold** tail](missing.png) after\n", "plain bold tail"),
    ("before ![前缀 *重点* **重要** `code` 后缀](missing.png) after\n", "前缀 重点 重要 code 后缀"),
    ("before ![first\nsecond](missing.png) after\n", "first second"),
  ] {
    let doc = parse(source);
    let Block::Paragraph(runs) = &doc.segments[0].block else {
      panic!("ordinary editable paragraph: {source}");
    };
    let (alt, alt_source) = runs
      .iter()
      .find_map(|run| match run {
        Inline::Image { alt, alt_source, .. } => Some((alt.clone(), alt_source.clone())),
        _ => None,
      })
      .unwrap();
    assert_eq!(alt, expected);
    assert!(alt_source.is_some());
  }

  for spelling in ["[shown][Ref]", "[Ref][]", "[Ref]", "[**bold** and *italic*][Ref]"] {
    let source = format!("before {spelling} after\n\n[Ref]: https://example.com/ \"title\"\n");
    let doc = parse(&source);
    let Block::Paragraph(runs) = &doc.segments[0].block else {
      panic!("reference paragraph must be editable: {spelling}");
    };
    assert!(runs.iter().any(|run| run
      .marks()
      .link
      .as_ref()
      .is_some_and(|l| l.href == "https://example.com/" && l.reference.is_some())));
  }

  let ref_img = parse("before ![**picture**][image] after\n\n[image]: sample.png \"title\"\n");
  let Block::Paragraph(runs) = &ref_img.segments[0].block else {
    panic!("reference image paragraph must be editable");
  };
  assert!(runs.iter().any(|run| matches!(
    run,
    Inline::Image { alt, reference: Some(_), alt_source: Some(_), .. } if alt == "picture"
  )));

  for alt in [r"a \] b", "`[code]` and **bold**", "a [bracket] b", "outer ![inner](other.png)"] {
    let source = format!("before ![{alt}](sample.png) after\n");
    let doc = parse(&source);
    let Block::Paragraph(runs) = &doc.segments[0].block else {
      panic!("{source}");
    };
    assert!(runs
      .iter()
      .any(|run| matches!(run, Inline::Image { alt_source: Some(s), .. } if s.source == alt)));
  }

  let multi = parse(
    "[**one** two][MiXeD label] [three][MiXeD label]\r\n\r\n[MiXeD label]: https://example.com/ \"t\"\r\n",
  );
  let Block::Paragraph(runs) = &multi.segments[0].block else {
    panic!();
  };
  let ids: Vec<_> = runs
    .iter()
    .filter_map(|run| run.marks().link.as_ref()?.reference.as_ref().map(|r| r.source_id))
    .collect();
  assert_eq!(ids[0], ids[1]);
  assert_ne!(ids[0], *ids.last().unwrap());
}
