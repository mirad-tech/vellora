use vellora_md::{parse, Block, Inline};

fn math_runs(block: &Block) -> Vec<(String, bool, String)> {
  let runs = match block {
    Block::Paragraph(runs) | Block::Heading { content: runs, .. } => runs.clone(),
    Block::Table(table) => table.rows.iter().flatten().flatten().cloned().collect(),
    _ => Vec::new(),
  };
  runs
    .into_iter()
    .filter_map(|run| match run {
      Inline::Math { tex, display, source, .. } => Some((tex, display, source)),
      _ => None,
    })
    .collect()
}

#[test]
fn inline_and_display_math_keep_their_authored_source() {
  let doc = parse("质能方程 $E = mc^2$ 很有名。\n\n$$\n\\int_0^1 x\\,dx\n$$\n");
  assert_eq!(
    math_runs(&doc.segments[0].block),
    vec![("E = mc^2".to_string(), false, "$E = mc^2$".to_string())]
  );
  let display = math_runs(&doc.segments[1].block);
  assert_eq!(display.len(), 1);
  assert!(display[0].1);
  assert_eq!(display[0].2, "$$\n\\int_0^1 x\\,dx\n$$");
  assert_eq!(display[0].0.trim(), "\\int_0^1 x\\,dx");
}

#[test]
fn prices_and_escaped_dollars_stay_text() {
  for source in ["It costs $5 and $10 today.\n", "Escaped \\$x\\$ stays text.\n", "A lone $ sign.\n"] {
    let doc = parse(source);
    assert!(math_runs(&doc.segments[0].block).is_empty(), "{source}");
    assert!(matches!(doc.segments[0].block, Block::Paragraph(_)), "{source}");
  }
}

#[test]
fn math_in_headings_tables_and_emphasis_is_structured() {
  let doc = parse("# 欧拉公式 $e^{i\\pi}+1=0$\n");
  assert_eq!(math_runs(&doc.segments[0].block).len(), 1);

  let doc = parse("| a | b |\n|---|---|\n| $x^2$ | $\\frac{1}{2}$ |\n");
  assert_eq!(math_runs(&doc.segments[0].block).len(), 2);

  let doc = parse("**粗体 $a+b$**\n");
  let Block::Paragraph(runs) = &doc.segments[0].block else { panic!("paragraph") };
  assert!(runs.iter().any(|run| matches!(run, Inline::Math { marks, .. } if marks.bold)));
}

#[test]
fn math_inside_image_alt_is_alt_text() {
  let doc = parse("![公式 $x$](missing.png)\n");
  let Block::Paragraph(runs) = &doc.segments[0].block else { panic!("paragraph") };
  assert!(runs.iter().any(|run| matches!(run, Inline::Image { alt, .. } if alt == "公式 x")));
  assert!(math_runs(&doc.segments[0].block).is_empty());
}

#[test]
fn plain_text_carries_the_formula() {
  let doc = parse("面积 $\\pi r^2$\n");
  assert_eq!(doc.plain_text(), "面积 \\pi r^2");
}
