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

/// Every formula source anywhere in the document, containers included.
fn all_sources(source: &str) -> Vec<String> {
  fn walk(block: &Block, found: &mut Vec<String>) {
    match block {
      Block::BlockQuote(children) => children.iter().for_each(|child| walk(child, found)),
      Block::List(list) => list.items.iter().flatten().for_each(|child| walk(child, found)),
      other => found.extend(math_runs(other).into_iter().map(|(_, _, source)| source)),
    }
  }
  let mut found = Vec::new();
  parse(source).segments.iter().for_each(|segment| walk(&segment.block, &mut found));
  found
}

#[test]
fn a_closing_fence_is_not_taken_for_an_opener() {
  for source in [
    "$$E = mc^2\n$$\n# Title\n- one\n- two\n$$\nF = ma\n$$\n",
    "$$E = mc^2\n$$\n# Title\n- one\n$$F = ma$$\n",
    "$$\na\n$$.\n# Title\n- one\n$$\nb\n$$\n",
    "see $$x\n$$\n# Title\n- one\n$$\nb\n$$\n",
  ] {
    let export = vellora_md::html::export(source);
    let html = format!("{:?}", export.parts);
    assert!(html.contains("<h1"), "{source:?} {html}");
    assert!(html.contains("<li>one"), "{source:?} {html}");
    assert_eq!(vellora_md::outline::heading_offsets(source).len(), 1, "{source:?}");
  }
}

#[test]
fn text_that_is_not_a_formula_keeps_its_bytes() {
  for source in ["<div>\n$$\n- a\n$$\n</div>\n", "    $$\n    - a\n    $$\n", "```\n$$\n- a\n$$\n```\n"] {
    assert!(all_sources(source).is_empty(), "{source:?}");
    assert!(vellora_md::html::export(source).to_html().contains("- a"), "{source:?}");
  }
}

#[test]
fn code_boundaries_do_not_absorb_following_display_math() {
  for prefix in ["> ```\n> code\n\n", "```inline code```\n\n", "- ```\n  $$\n  ```\n\n"] {
    let input = format!("{prefix}$$a\n+ b\n$$\n");
    assert_eq!(all_sources(&input), ["$$a\n+ b\n$$"], "{input:?}");
  }
}

#[test]
fn indented_code_does_not_consume_the_next_math_opener() {
  for code in ["    $$", "    code $$", "\t$$"] {
    let input = format!("{code}\n$$a\n+ b\n$$\n");
    assert_eq!(all_sources(&input), ["$$a\n+ b\n$$"], "{input:?}");
  }
}

#[test]
fn formula_sources_carry_no_container_prefix() {
  let formula = "$$\na\nb\n$$".to_string();
  for source in [
    "> $$\n> a\n> b\n> $$\n",
    "> quote\n> $$\n> a\n> b\n> $$\n",
    "> > $$\n> > a\n> > b\n> > $$\n",
    "- item\n\n  $$\n  a\n  b\n  $$\n",
    "- item\n  $$\n  a\n  b\n  $$\n",
    "> - item\n>\n>   $$\n>   a\n>   b\n>   $$\n",
    "1. > $$\n   > a\n   > b\n   > $$\n",
  ] {
    assert_eq!(all_sources(source), vec![formula.clone()], "{source:?}");
    assert_eq!(all_sources(&source.replace('\n', "\r\n")), vec![formula.clone()], "crlf {source:?}");
  }
}

#[test]
fn block_like_lines_stay_inside_quoted_and_listed_formulas() {
  for source in [
    "> $$\n> a\n> + b\n> - c\n> > d\n> $$\n",
    "- item\n\n  $$\n  a\n  + b\n  - c\n  > d\n  $$\n",
    "$$a\n+ b\n- c\n> d\n$$\n",
  ] {
    let sources = all_sources(source);
    assert_eq!(sources.len(), 1, "{source:?}");
    assert!(
      sources[0].contains("+ b") && sources[0].contains("- c") && sources[0].contains("> d"),
      "{sources:?}"
    );
  }
}

#[test]
fn display_math_protects_markers_after_text_and_list_prefixes() {
  use vellora_md::html::Part;
  for source in [
    "- $$\n  a\n  + b\n  $$\n",
    "$$\na\n+ b\n$$.\n",
    "see $$a\n+ b\n$$\n",
    "10. item\n\n    $$\n    a\n    + b\n    $$\n",
  ] {
    for marker in ["+ b", "# x"] {
      let input = source.replace("+ b", marker);
      let formula = if input.starts_with("see") { "$$a" } else { "$$\na" };
      assert_eq!(all_sources(&input), [format!("{formula}\n{marker}\n$$")], "{input:?}");
      assert!(vellora_md::outline::heading_offsets(&input).is_empty(), "{input:?}");
      let parts = vellora_md::html::export(&input).parts;
      assert!(
        parts.iter().any(|part| matches!(part, Part::Math { tex, display: true } if tex.contains(marker))),
        "{parts:?}"
      );
    }
  }
}

#[test]
fn quoted_formula_tex_carries_no_quote_markers() {
  for source in ["> $$\n> a\n> b\n> $$\n", "> $$\n> a\n> + b\n> $$\n"] {
    let doc = parse(source);
    let Block::BlockQuote(children) = &doc.segments[0].block else { panic!("quote: {source:?}") };
    let runs = math_runs(&children[0]);
    assert!(!runs[0].0.contains('>'), "{:?}", runs[0].0);
  }
}

#[test]
fn same_line_close_and_open_keep_both_multiline_formulas() {
  let source = "word $$a\n+ b\n$$ and $$c\n+ d\n$$\n";
  let doc = parse(source);
  assert_eq!(doc.segments.len(), 1, "{:?}", doc.segments);
  let Block::Paragraph(runs) = &doc.segments[0].block else {
    panic!("expected paragraph, got {:?}", doc.segments[0].block);
  };
  let formulas = math_runs(&doc.segments[0].block);
  assert_eq!(
    formulas,
    vec![
      ("a\n+ b\n".to_string(), true, "$$a\n+ b\n$$".to_string()),
      ("c\n+ d\n".to_string(), true, "$$c\n+ d\n$$".to_string()),
    ]
  );
  assert!(runs.iter().any(|r| matches!(r, Inline::Text { text, .. } if text == " and ")));
  assert!(vellora_md::outline::heading_offsets(source).is_empty());
  let export = vellora_md::html::export(source);
  assert_eq!(
    export.parts.iter().filter(|p| matches!(p, vellora_md::html::Part::Math { display: true, .. })).count(),
    2,
    "{:?}",
    export.parts
  );
  assert!(!export.to_html().contains("<ul"), "{}", export.to_html());

  let mixed = "word $$a\n+ b\n$$ and $$c$$ and $$d\n+ e\n$$\n";
  assert_eq!(all_sources(mixed), vec!["$$a\n+ b\n$$", "$$c$$", "$$d\n+ e\n$$"]);
  let after_close = "word $$a\n+ b\n$$ and $$c$$\n# Title\n- one\n";
  assert_eq!(all_sources(after_close), vec!["$$a\n+ b\n$$", "$$c$$"]);
  assert_eq!(vellora_md::outline::heading_offsets(after_close).len(), 1);
  let html = vellora_md::html::export(after_close).to_html();
  assert!(html.contains("<h1") && html.contains("<li>one"), "{html}");
}

#[test]
fn list_block_comments_do_not_consume_following_math() {
  for comment in [
    "- <!--\n\n  $$\n  -->",
    "1. <!--\n\n   $$\n   -->",
    "> - <!--\n>\n>   $$\n>   -->",
    "- <!--\n\n  $$\n  --> $$",
  ] {
    let input = format!("{comment}\nword $$a\n+ b\n$$\n");
    assert_eq!(all_sources(&input), ["$$a\n+ b\n$$"], "{input:?}");
    let export = vellora_md::html::export(&input);
    assert!(
      export.parts.iter().any(|part| matches!(
        part, vellora_md::html::Part::Math { display: true, tex } if tex == "a\n+ b\n"
      )),
      "{input:?}: {:?}",
      export.parts
    );
  }
}

#[test]
fn html_comment_dollars_do_not_corrupt_following_math() {
  for source in [
    "<!-- $$ -->\nword $$a\n+ b\n$$\n",
    "<!-->\nword $$a\n+ b\n$$\n",
    "<!--->\nword $$a\n+ b\n$$\n",
    "<!--\n$$\n-->\nword $$a\n+ b\n$$\n",
    "<!--\n\n$$\n\n-->\nword $$a\n+ b\n$$\n",
    "    <!--\n$$a\n+ b\n$$\n",
    "> <!--\n\n$$a\n+ b\n$$\n",
    "`<!-- $$ -->` word $$a\n+ b\n$$\n",
  ] {
    let sources = all_sources(source);
    assert_eq!(sources, vec!["$$a\n+ b\n$$"], "{source:?}");
    let export = vellora_md::html::export(source);
    assert!(
      export
        .parts
        .iter()
        .any(|p| matches!(p, vellora_md::html::Part::Math { tex, display: true } if tex.contains("+ b"))),
      "{source:?} -> {:?}",
      export.parts
    );
    assert!(!export.to_html().contains("<ul"), "{source:?} -> {}", export.to_html());
  }

  // Inline HTML comment on the same line, or an HTML comment inside a quote,
  // falls back to RawSource in the editor model while HTML export keeps the formula.
  for source in ["word <!-- $$ --> $$a\n+ b\n$$\n", "> <!-- $$ -->\n> word $$a\n> + b\n> $$\n"] {
    let export = vellora_md::html::export(source);
    assert!(
      export
        .parts
        .iter()
        .any(|p| matches!(p, vellora_md::html::Part::Math { tex, display: true } if tex.contains("+ b"))),
      "{source:?} -> {:?}",
      export.parts
    );
    assert!(!export.to_html().contains("<ul"), "{source:?} -> {}", export.to_html());
  }

  let commented_only = "<!--\n$$\n+ a\n$$\n-->\n";
  assert!(all_sources(commented_only).is_empty(), "{commented_only:?}");

  let comment_in_math = "word $$a <!-- x\n+ b\n$$\n";
  assert_eq!(all_sources(comment_in_math), vec!["$$a <!-- x\n+ b\n$$"]);

  // Unclosed mid-line `<!--` ends at the blank line and must not hide later math.
  let unclosed_inline = "word <!-- unclosed\n\n$$a\n+ b\n$$\n";
  assert_eq!(all_sources(unclosed_inline), vec!["$$a\n+ b\n$$"]);
  assert!(!vellora_md::html::export(unclosed_inline).to_html().contains("<ul"));

  // HTML block type 2 closing line consumes trailing `$$` on that line.
  let block_comment_single = "<!-- $$ --> $$a\n# Title\n- one\n$$b\n+ c\n$$\n";
  assert_eq!(all_sources(block_comment_single), vec!["$$b\n+ c\n$$"]);
  assert_eq!(vellora_md::outline::heading_offsets(block_comment_single).len(), 1);
  let block_single_export = vellora_md::html::export(block_comment_single);
  let block_single_html = block_single_export.to_html();
  assert!(block_single_html.contains("<h1") && block_single_html.contains("<li>one"), "{block_single_html}");
  assert!(block_single_export
    .parts
    .iter()
    .any(|p| matches!(p, vellora_md::html::Part::Math { tex, display: true } if tex.contains("+ c"))));

  let block_comment_multi = "<!--\n--> $$a\n$$b\n+ c\n$$\n";
  assert_eq!(all_sources(block_comment_multi), vec!["$$b\n+ c\n$$"]);
  assert!(!vellora_md::html::export(block_comment_multi).to_html().contains("<ul"));

  // Short inline HTML comments and inline multiline comments close cleanly.
  for source in
    ["word <!--> $$a\n+ b\n$$\n", "word <!---> $$a\n+ b\n$$\n", "word <!--\n$$\n--> $$a\n+ b\n$$\n"]
  {
    let export = vellora_md::html::export(source);
    assert!(
      export
        .parts
        .iter()
        .any(|p| matches!(p, vellora_md::html::Part::Math { tex, display: true } if tex.contains("+ b"))),
      "{source:?} -> {:?}",
      export.parts
    );
    assert!(!export.to_html().contains("<ul"), "{source:?} -> {}", export.to_html());
  }

  // Backticks inside multiline display math must not hide the closing `$$`.
  let backtick_in_math = "$$a\n+ b\n`x $$ and `y\n";
  assert_eq!(all_sources(backtick_in_math), vec!["$$a\n+ b\n`x $$"]);
}

#[test]
fn inline_code_matching_display_math_stays_separate() {
  let source = "word `$$a b$$` then $$\na\nb\n$$\n";
  let doc = parse(source);
  assert_eq!(doc.segments.len(), 1);
  let Block::Paragraph(runs) = &doc.segments[0].block else { panic!("paragraph") };
  assert!(runs.iter().any(|r| matches!(r, Inline::Code { text, .. } if text == "$$a b$$")));
  assert_eq!(
    math_runs(&doc.segments[0].block),
    vec![("\na\nb\n".to_string(), true, "$$\na\nb\n$$".to_string())]
  );
}
