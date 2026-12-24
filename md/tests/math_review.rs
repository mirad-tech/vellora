//! Display math cases from the 2026-12-24 review of d41a980.
use vellora_md::{parse, Block};

#[test]
fn a_closing_dollar_line_does_not_open_a_second_formula() {
  let doc = parse("$$E = mc^2\n$$\n# Title\n- one\n- two\n$$\nF = ma\n$$\n");
  let kinds: Vec<&str> = doc
    .segments
    .iter()
    .map(|s| match &s.block {
      Block::Heading { .. } => "heading",
      Block::List(_) => "list",
      Block::Paragraph(_) => "paragraph",
      _ => "other",
    })
    .collect();
  assert!(kinds.contains(&"heading"), "{kinds:?}");
  assert!(kinds.contains(&"list"), "{kinds:?}");
}

#[test]
fn a_formula_whose_lines_start_like_blocks_is_still_one_formula() {
  let doc = parse("$$\na\n+ b\n$$\n");
  assert_eq!(doc.segments.len(), 1);
  assert!(matches!(doc.segments[0].block, Block::Paragraph(_)));
}

fn quote_math_source(source: &str) -> String {
  let doc = parse(source);
  let Block::BlockQuote(blocks) = &doc.segments[0].block else { panic!("{:?}", doc.segments[0].block) };
  for block in blocks {
    if let Block::Paragraph(runs) = block {
      for run in runs {
        if let vellora_md::Inline::Math { source, display: true, .. } = run {
          return source.clone();
        }
      }
    }
  }
  panic!("no display math in {source:?}");
}

#[test]
fn quoted_display_math_source_has_no_quote_markers() {
  assert_eq!(quote_math_source("> quote\n> $$\n> a\n> b\n> $$\n"), "$$\na\nb\n$$");
  assert_eq!(quote_math_source("> $$\n> a\n> $$\n"), "$$\na\n$$");
}
