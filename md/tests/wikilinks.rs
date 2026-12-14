use vellora_md::wikilink::{scan, WIKILINK_SCHEME};
use vellora_md::{parse, splice_markdown, Block, Inline, ReferenceKind};

fn runs(block: &Block) -> &[Inline] {
  match block {
    Block::Paragraph(runs) | Block::Heading { content: runs, .. } => runs,
    other => panic!("not an inline block: {other:?}"),
  }
}

/// (shown text, label, authored inner text) of every wiki link run.
fn wiki_runs(inlines: &[Inline]) -> Vec<(String, String, String)> {
  inlines
    .iter()
    .filter_map(|run| {
      let Inline::Text { text, marks } = run else { return None };
      let link = marks.link.as_ref()?;
      let reference = link.reference.as_ref()?;
      (reference.kind == ReferenceKind::Wiki).then(|| {
        assert_eq!(link.href, format!("{WIKILINK_SCHEME}{}", reference.label));
        (text.clone(), reference.label.clone(), reference.text_source.clone())
      })
    })
    .collect()
}

#[test]
fn every_spelling_becomes_a_link_run_with_its_authored_text() {
  let doc = parse("See [[笔记]], [[笔记|别名]], [[笔记#标题]] and [[ 笔记#标题 | 别名 ]].\n");
  let runs = runs(&doc.segments[0].block);
  assert_eq!(
    wiki_runs(runs),
    [
      ("笔记".into(), "笔记".into(), "笔记".into()),
      ("别名".into(), "笔记".into(), "笔记|别名".into()),
      ("笔记#标题".into(), "笔记#标题".into(), "笔记#标题".into()),
      ("别名".into(), "笔记#标题".into(), " 笔记#标题 | 别名 ".into()),
    ]
  );
  // The text between the links stays ordinary text.
  let plain: String = runs.iter().map(Inline::plain).collect();
  assert_eq!(plain, "See 笔记, 别名, 笔记#标题 and 别名.");
}

#[test]
fn marks_around_a_link_stay_on_the_run() {
  let doc = parse("**[[a]]** and *x [[b]] y*\n");
  let runs = runs(&doc.segments[0].block);
  let bold = runs.iter().find(|r| r.plain() == "a").unwrap();
  assert!(bold.marks().bold && bold.marks().link.is_some());
  let italic = runs.iter().find(|r| r.plain() == "b").unwrap();
  assert!(italic.marks().italic && italic.marks().link.is_some());
}

#[test]
fn code_blocks_code_spans_html_and_links_keep_brackets() {
  let source =
    "`[[code]]`\n\n```\n[[fenced]]\n```\n\n<div>\n[[html]]\n</div>\n\n[text [[in]]](u) \\[\\[escaped\\]\\]\n";
  let doc = parse(source);
  for segment in &doc.segments {
    if let Block::Paragraph(runs) = &segment.block {
      assert!(wiki_runs(runs).is_empty(), "{runs:?}");
    }
  }
  assert!(scan(source).0.is_empty());
  match &doc.segments[1].block {
    Block::CodeBlock { text, .. } => assert_eq!(text, "[[fenced]]\n"),
    other => panic!("{other:?}"),
  }
}

#[test]
fn headings_lists_quotes_and_table_cells_hold_links() {
  let doc = parse("# Go to [[a]]\n\n- [[b]]\n\n> [[c|C]]\n\n| x |\n|---|\n| [[d\\|D]] |\n");
  assert_eq!(wiki_runs(runs(&doc.segments[0].block))[0].1, "a");
  let Block::List(list) = &doc.segments[1].block else { panic!() };
  assert_eq!(wiki_runs(runs(&list.items[0][0]))[0].1, "b");
  let Block::BlockQuote(quote) = &doc.segments[2].block else { panic!() };
  assert_eq!(wiki_runs(runs(&quote[0]))[0].0, "C");
  let Block::Table(table) = &doc.segments[3].block else { panic!() };
  assert_eq!(wiki_runs(&table.rows[0][0]), [("D".into(), "d".into(), "d\\|D".into())]);
}

#[test]
fn link_ids_match_between_the_plan_and_the_index() {
  let source = "---\ntitle: x\n---\n\nIntro [[a]] then [[b|B]]\n";
  let doc = parse(source);
  let ids: Vec<usize> = doc
    .segments
    .iter()
    .filter_map(|segment| match &segment.block {
      Block::Paragraph(runs) => Some(runs.clone()),
      _ => None,
    })
    .flatten()
    .filter_map(|run| run.marks().link.as_ref()?.reference.as_ref().map(|r| r.source_id))
    .collect();
  let scanned: Vec<usize> = scan(source).0.iter().map(|o| o.id).collect();
  assert_eq!(ids, scanned);
}

#[test]
fn untouched_documents_round_trip_byte_for_byte() {
  for source in [
    "[[a]] and [[b|c]]\r\n\r\n# [[h#x]]\r\n",
    "\u{feff}[[a]]\n\n| [[t\\|T]] |\n|---|\n",
    "- [[a]]\n  - [[b]]\n",
  ] {
    let doc = parse(source);
    let joined: String = doc.segments.iter().map(|s| s.source.as_str()).collect();
    assert_eq!(joined, source);
    assert_eq!(splice_markdown(source, &[]).unwrap(), source);
  }
}
