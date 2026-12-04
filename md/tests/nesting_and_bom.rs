//! Inputs that used to break the parser's contract: nesting deep enough to
//! overflow a worker thread's stack, and a UTF-8 byte order mark in front of
//! the first block.

use vellora_md::parse::MAX_NESTING_DEPTH;
use vellora_md::{parse, splice_markdown, to_markdown, Block, PreservedMarkdown};

/// Runs `f` on a thread with a 1 MiB stack, the Windows default for the Qt
/// worker pool that opens documents.
fn on_small_stack(f: impl FnOnce() + Send + 'static) {
  std::thread::Builder::new().stack_size(1024 * 1024).spawn(f).unwrap().join().expect("small-stack thread");
}

fn depth(block: &Block) -> usize {
  match block {
    Block::BlockQuote(children) => 1 + children.iter().map(depth).max().unwrap_or(0),
    Block::List(list) => 1 + list.items.iter().flatten().map(depth).max().unwrap_or(0),
    _ => 0,
  }
}

fn indented_list(levels: usize) -> String {
  (0..levels).map(|level| format!("{}- a\n", "  ".repeat(level))).collect()
}

#[test]
fn deeply_nested_markdown_parses_on_a_one_megabyte_stack_and_keeps_its_bytes() {
  on_small_stack(|| {
    for source in [
      format!("{} x", ">".repeat(2000)),
      format!("{}x\n", "> - ".repeat(1000)),
      indented_list(1000),
      format!("{} x\n\ntail\n", ">".repeat(30000)),
    ] {
      let document = parse(&source);
      let joined: String = document.segments.iter().map(|segment| segment.source.as_str()).collect();
      assert_eq!(joined, source);
      assert!(matches!(document.segments[0].block, Block::RawSource(_)));
      for segment in &document.segments {
        assert!(depth(&segment.block) <= MAX_NESTING_DEPTH);
      }
      let mut preserved = PreservedMarkdown::new(&source);
      assert_eq!(preserved.serialize(), source);
      assert!(!preserved.is_dirty());
      // Every recursive walk of the model stays within the stack.
      let copy = preserved.document().clone();
      assert!(copy.content_eq(preserved.document()));
      let _ = (
        copy.plain_text(),
        to_markdown(&copy, "\n"),
        vellora_md::model::block_digest(&copy.segments[0].block),
      );
      // Editing another block keeps the deep block's bytes.
      if let Some(last) = preserved.document().segments.len().checked_sub(1).filter(|last| *last > 0) {
        let written = splice_markdown(&source, &[(last, "TAIL".into())]).unwrap();
        assert!(written.starts_with(&preserved.document().segments[0].source));
        preserved.replace(&written);
      }
    }
  });
}

#[test]
fn nesting_up_to_the_limit_stays_structured() {
  let at_limit = format!("{} x\n", ">".repeat(MAX_NESTING_DEPTH));
  let document = parse(&at_limit);
  assert_eq!(depth(&document.segments[0].block), MAX_NESTING_DEPTH);
  let over = format!("{} x\n", ">".repeat(MAX_NESTING_DEPTH + 1));
  assert!(matches!(parse(&over).segments[0].block, Block::RawSource(_)));
  // Only the block that is too deep falls back; its neighbours stay structured.
  let mixed = format!("# Title\n\n{}\n\n- one\n- two\n", over.trim_end());
  let document = parse(&mixed);
  assert!(matches!(document.segments[0].block, Block::Heading { .. }));
  assert!(matches!(document.segments[1].block, Block::RawSource(_)));
  assert!(matches!(document.segments[2].block, Block::List(_)));
}

#[test]
fn byte_order_mark_does_not_hide_the_first_block() {
  let bom = "\u{feff}";
  let heading = parse(&format!("{bom}# T\n\nbody\n"));
  assert!(matches!(&heading.segments[0].block, Block::Heading { level: 1, .. }));
  assert_eq!(heading.segments[0].block.plain_text(), "T");

  let list = parse(&format!("{bom}- a\n- b\n"));
  let Block::List(list) = &list.segments[0].block else { panic!("{:?}", list.segments[0].block) };
  assert_eq!(list.items.len(), 2);

  let table = parse(&format!("{bom}| a | b |\n| - | - |\n| 1 | 2 |\n"));
  assert!(matches!(table.segments[0].block, Block::Table(_)));

  let fence = parse(&format!("{bom}```\nc\n```\n\nafter\n"));
  assert!(matches!(&fence.segments[0].block, Block::CodeBlock { text, .. } if text == "c\n"));
  assert!(matches!(fence.segments[1].block, Block::Paragraph(_)));

  let frontmatter = parse(&format!("{bom}---\ntitle: x\n---\n# T\n"));
  assert!(matches!(&frontmatter.segments[0].block, Block::RawSource(text) if text == "---\ntitle: x\n---"));
  assert!(matches!(frontmatter.segments[1].block, Block::Heading { .. }));
}

#[test]
fn byte_order_mark_round_trips_through_parse_export_and_splice() {
  for source in [
    "\u{feff}# T\n\nx\n",
    "\u{feff}# T\r\n\r\nx\r\n",
    "\u{feff}- a\n- b\n",
    "\u{feff}```\nc\n```\n",
    "\u{feff}",
    "\u{feff}\n\nbody\n",
  ] {
    let document = parse(source);
    assert!(document.segments[0].source.starts_with('\u{feff}'), "{source:?}");
    let joined: String = document.segments.iter().map(|segment| segment.source.as_str()).collect();
    assert_eq!(joined, source);
    assert_eq!(PreservedMarkdown::new(source).serialize(), source);
    assert_eq!(splice_markdown(source, &[]).unwrap(), source);
  }
  // Replacing, or removing, the first block keeps the file's BOM.
  assert_eq!(splice_markdown("\u{feff}# T\n\nx", &[(0, "# T2".into())]).unwrap(), "\u{feff}# T2\n\nx");
  assert_eq!(splice_markdown("\u{feff}# T\n\nx\n", &[(0, "".into())]).unwrap(), "\u{feff}x\n");
  assert_eq!(
    splice_markdown("\u{feff}# T\n\nx\n", &[(0, "\u{feff}# A".into())]).unwrap(),
    "\u{feff}# A\n\nx\n"
  );
  // The AST exporter keeps it too.
  let mut preserved = PreservedMarkdown::new("\u{feff}# T\n\nx\n");
  vellora_md::insert_at_start(preserved.document_mut(), "New ");
  assert_eq!(preserved.serialize(), "\u{feff}# New T\n\nx\n");
}

#[test]
fn heading_offsets_count_the_byte_order_mark() {
  assert_eq!(vellora_md::outline::heading_offsets("\u{feff}# T\n\n## U\n"), vec![(1, 3), (2, 8)]);
}
