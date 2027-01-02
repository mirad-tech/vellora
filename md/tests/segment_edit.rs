//! Segment splicing is what keeps untouched Markdown bytes byte-identical while
//! the reading view edits one block at a time.

use vellora_md::{parse, splice_markdown};

#[test]
fn splice_replaces_splits_deletes_and_rejects_bad_batches() {
  assert_eq!(
    splice_markdown("alpha\n\nbeta\n\ngamma\n", &[(1, "BETA!".into())]).unwrap(),
    "alpha\n\nBETA!\n\ngamma\n"
  );
  let task_written =
    splice_markdown("- [ ] todo\n- [x] done\n\nbody\n", &[(1, "body edited".into())]).unwrap();
  assert!(task_written.starts_with("- [ ] todo\n- [x] done\n"), "{task_written:?}");
  assert!(task_written.contains("body edited"), "{task_written:?}");
  assert_eq!(
    splice_markdown("one\n\ntwo\n", &[(0, "first line\n\nsecond line".into())]).unwrap(),
    "first line\n\nsecond line\n\ntwo\n"
  );
  assert_eq!(splice_markdown("a\n\nb\n\nc\n", &[(0, "A".into()), (2, "C".into())]).unwrap(), "A\n\nb\n\nC\n");
  assert!(splice_markdown("only\n", &[(9, "nope".into())]).is_err());
  assert!(splice_markdown("a\n\nb\n\nc\n", &[(0, "A".into()), (9, "bad".into())]).is_err());
  assert!(splice_markdown("a\n\nb\n\nc\n", &[(0, "A".into()), (0, "B".into())]).is_err());
  assert_eq!(splice_markdown("a\n\nb\n\nc\n", &[(1, String::new())]).unwrap(), "a\n\nc\n");
  assert_eq!(splice_markdown("a\n\nc\n", &[(0, String::new()), (1, String::new())]).unwrap(), "");
  let mixed = "\r\nalpha\r\n\r\nbeta\n\ngamma\r";
  assert_eq!(parse(mixed).segments.iter().map(|s| s.source.as_str()).collect::<String>(), mixed);
  assert_eq!(splice_markdown(mixed, &[(1, "BETA".into())]).unwrap(), "\r\nalpha\r\n\r\nBETA\n\ngamma\r");
  let with_ref = "alpha\n\n[ref]: https://example.com\n\nbeta\n";
  assert!(splice_markdown(with_ref, &[(0, "ALPHA".into())])
    .unwrap()
    .contains("[ref]: https://example.com\n\n"));
  let tasks = parse("- [ ] todo\n- [x] done\n");
  assert!(
    matches!(&tasks.segments[0].block, vellora_md::Block::List(list) if list.tasks == vec![Some(false), Some(true)])
  );
}

#[test]
fn pure_splice_preserves_final_boundary_and_inserts_into_empty_document() {
  for (source, expected) in [("old\n", "new\n"), ("old", "new"), ("old\r\n\r\n", "new\r\n\r\n"), ("", "new")]
  {
    assert_eq!(vellora_md::splice_markdown(source, &[(0, "new".into())]).unwrap(), expected);
  }
  assert_eq!(vellora_md::splice_markdown("a\n\nb\n", &[(0, "A\n\n".into())]).unwrap(), "A\n\nb\n");
  assert_eq!(vellora_md::splice_markdown("old\n", &[(0, "9) a\n10) b".into())]).unwrap(), "9) a\n10) b\n");
}

#[test]
fn splice_keeps_the_next_block_separate_when_a_tight_block_is_replaced() {
  for (source, index, markdown, expected) in [
    // A heading or a fence needs no blank line before the next block; a
    // paragraph does, or the next line becomes its lazy continuation.
    ("# H\npara\n", 0, "plain", "plain\n\npara\n"),
    ("```\ncode\n```\nafter\n", 0, "para", "para\n\nafter\n"),
    ("# H\r\npara\r\n", 0, "plain", "plain\r\n\r\npara\r\n"),
    ("# H\n[r]: https://example.com\n", 0, "plain", "plain\n\n[r]: https://example.com\n"),
    // Removing the block between two others must not join them either.
    ("para1\n```\ncode\n```\npara2\n", 1, "", "para1\n\npara2\n"),
    // A replacement that would turn the previous paragraph into a setext heading.
    ("para\n# H\n", 1, "===", "para\n\n===\n"),
  ] {
    let written = vellora_md::splice_markdown(source, &[(index, markdown.into())]).unwrap();
    assert_eq!(written, expected, "{source:?}");
    let before = parse(source).segments.len();
    let after = parse(&written).segments.len();
    let removed = usize::from(markdown.is_empty());
    assert_eq!(after, before - removed, "{source:?} -> {written:?}");
  }
}

#[test]
fn splice_adds_no_blank_line_where_the_boundary_already_holds() {
  for (source, index, markdown, expected) in [
    ("# H\npara\n", 0, "# Changed", "# Changed\npara\n"),
    ("# H\npara\n", 1, "other", "# H\nother\n"),
    ("# H\n```\ncode\n```\n", 0, "## H2", "## H2\n```\ncode\n```\n"),
    ("a\n\nb\n", 0, "A", "A\n\nb\n"),
    ("# H\npara\n", 0, "# H", "# H\npara\n"),
  ] {
    assert_eq!(
      vellora_md::splice_markdown(source, &[(index, markdown.into())]).unwrap(),
      expected,
      "{source:?}"
    );
  }
  // Unchanged segments are never re-spaced, even next to an edit elsewhere.
  let source = "# A\npara\n\n# B\nmore\n";
  assert_eq!(vellora_md::splice_markdown(source, &[(3, "MORE".into())]).unwrap(), "# A\npara\n\n# B\nMORE\n");
}

#[test]
fn splice_keeps_a_tight_list_tight_when_no_blank_line_can_separate() {
  // A blank line does not split two lists of the same kind; it would only make
  // the untouched list loose, so the pieces are joined as they are.
  for (source, index, markdown, expected) in
    [("- a\n- b\n# H\n", 1, "- c", "- a\n- b\n- c\n"), ("1. a\n2. b\n# H\n", 1, "3. c", "1. a\n2. b\n3. c\n")]
  {
    let written = vellora_md::splice_markdown(source, &[(index, markdown.into())]).unwrap();
    assert_eq!(written, expected, "{source:?}");
    assert!(!written.contains("\n\n"), "{written:?}");
  }
  // Removing what stood between two lists keeps the original bytes and adds
  // no further blank line.
  assert_eq!(
    vellora_md::splice_markdown("- a\n- b\n\npara\n\n- c\n", &[(1, String::new())]).unwrap(),
    "- a\n- b\n\n- c\n"
  );
  {}
}

#[test]
fn first_line_break_decides_the_line_ending() {
  assert_eq!(vellora_md::document_line_ending("a\nb\r\nc"), "\n");
  assert_eq!(vellora_md::document_line_ending("a\r\nb\nc"), "\r\n");
  assert_eq!(vellora_md::document_line_ending("a\rb\rc"), "\r");
  assert_eq!(vellora_md::document_line_ending("a"), "\n");
}

#[test]
fn a_cr_only_file_keeps_cr_in_an_edited_block() {
  let written = vellora_md::splice_markdown("a\r\rb\r", &[(0, "X\nY".to_string())]).unwrap();
  assert_eq!(written, "X\rY\r\rb\r");
}

#[test]
fn removing_every_later_block_ends_the_file_with_its_own_line_break() {
  // Select all and type: the first block is replaced and the rest removed.
  let cases = [
    ("# H\n\nBody\n", vec![(0, "X".to_string()), (1, String::new())], "X\n"),
    ("# H\n\nBody\n", vec![(0, "X\n\nY".to_string()), (1, String::new())], "X\n\nY\n"),
    ("---\ntitle: T\n---\n\nBody\n", vec![(0, "X".to_string()), (1, String::new())], "X\n"),
    ("a\r\n\r\nb\r\n\r\nc\r\n", vec![(0, "X".to_string()), (1, String::new()), (2, String::new())], "X\r\n"),
    ("a\n\nb", vec![(0, "X".to_string()), (1, String::new())], "X"),
    // Deleting the closing blocks of an untouched document.
    ("Para one\n\nPara two\n", vec![(1, String::new())], "Para one\n"),
    ("one\n\ntwo\n\nthree\n\n\n", vec![(1, String::new()), (2, String::new())], "one\n\n\n"),
    // Trailing spaces or tabs after the removed closing block are not kept.
    ("a\n\nb\n   ", vec![(0, "X".to_string()), (1, String::new())], "X"),
    ("Para one\n\nPara two\n  \n", vec![(1, String::new())], "Para one\n"),
    ("a\n\nb\n\t\r\n", vec![(1, String::new())], "a\r\n"),
    // Whitespace-only separator lines between blocks are removed, while the
    // file's own line ending style, BOM, and body trailing spaces are preserved.
    ("a\n  \nb\n\n", vec![(0, "X".to_string()), (1, String::new())], "X\n\n"),
    ("a\n\t\nb\n\n", vec![(0, "X".to_string()), (1, String::new())], "X\n\n"),
    ("a\n \t \n\nb\n\n", vec![(0, "X".to_string()), (1, String::new())], "X\n\n"),
    ("a\r\n  \r\nb\r\n\r\n", vec![(0, "X".to_string()), (1, String::new())], "X\r\n\r\n"),
    ("\u{feff}a\n  \nb\n\n", vec![(0, "X".to_string()), (1, String::new())], "\u{feff}X\n\n"),
    ("\u{feff}a  \r\n\t \r\nb\r\n\r\n", vec![(1, String::new())], "\u{feff}a  \r\n\r\n"),
    ("a  \n  \nb\n\n", vec![(0, "X  ".to_string()), (1, String::new())], "X  \n\n"),
    ("a  \n  \nb\n\n", vec![(1, String::new())], "a  \n\n"),
    ("a\n  \nb", vec![(0, "X".to_string()), (1, String::new())], "X"),
    ("a\n  \nb\n\n", vec![(0, "X\n  \nY  ".to_string()), (1, String::new())], "X\n  \nY  \n\n"),
  ];
  for (source, edits, expected) in cases {
    assert_eq!(splice_markdown(source, &edits).unwrap(), expected, "{source:?}");
  }
  // A removal in the middle keeps the separator between the blocks either side.
  assert_eq!(splice_markdown("a\n\nb\n\nc\n", &[(1, String::new())]).unwrap(), "a\n\nc\n");
}
