//! Neutral document model shared by the native view and the Markdown exporter.
//!
//! Two layers of fidelity are kept:
//!
//! 1. `Segment::source` holds the exact original bytes of every untouched
//!    top-level block (including the blank lines that separate it from the next
//!    block). Concatenating all sources reproduces the opened file byte for byte,
//!    so an unrelated edit cannot rewrite untouched constructs.
//! 2. `Block` is the structured form used for rendering, editing, search and
//!    outline. Only segments that actually changed are re-serialized.
//!
//! `RawSource` is the escape hatch the baseline already used: a construct the
//! model cannot represent (HTML, reference definitions, frontmatter)
//! keeps its source bytes instead of being silently flattened.

#[derive(Clone, Debug, PartialEq, Eq, Hash, Default)]
pub struct Document {
  pub segments: Vec<Segment>,
}

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct Segment {
  pub block: Block,
  /// Exact original source bytes for this segment, including trailing blank
  /// lines up to the next segment. Empty when the segment was created synthetically.
  pub source: String,
}

impl Segment {
  pub fn new(block: Block, source: String) -> Self {
    Self { block, source }
  }

  pub fn synthetic(block: Block) -> Self {
    Self { block, source: String::new() }
  }
}

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub enum Block {
  Paragraph(Vec<Inline>),
  Heading {
    level: u8,
    content: Vec<Inline>,
  },
  BlockQuote(Vec<Block>),
  List(List),
  Table(Table),
  CodeBlock {
    language: Option<String>,
    text: String,
  },
  HorizontalRule,
  /// Verbatim Markdown retained because the model cannot represent it.
  RawSource(String),
  /// `[^label]: ...`, numbered like the HTML export. Only an export's parse
  /// (`parse::parse_for_export`) makes one: the editor keeps it as source.
  FootnoteDefinition {
    label: String,
    number: usize,
    blocks: Vec<Block>,
  },
}

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct List {
  pub ordered: bool,
  pub start: u64,
  /// `)` or `.`; preserved so `9)` does not silently become `9.`.
  pub delimiter: char,
  pub items: Vec<Vec<Block>>,
  /// Aligned with items: ordinary item, unchecked task, or checked task.
  pub tasks: Vec<Option<bool>>,
  /// Preserve paragraph-separated item layout when a list is edited.
  pub loose: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Alignment {
  None,
  Left,
  Center,
  Right,
}

impl Alignment {
  pub fn as_str(self) -> &'static str {
    match self {
      Self::None => "none",
      Self::Left => "left",
      Self::Center => "center",
      Self::Right => "right",
    }
  }
}

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct Table {
  /// Preview-only HTML cell spans, in authored cell order, header then body rows.
  /// Empty for Markdown tables. Never used to regenerate the retained raw source.
  pub spans: Vec<Vec<(usize, usize)>>,
  /// Preview-only authored th/td and scope, in the same cell order as spans.
  /// Empty for Markdown tables, whose first row is always a column header.
  pub cell_headers: Vec<Vec<CellHeader>>,
  pub header_is_body: bool,
  pub align: Vec<Alignment>,
  pub header: Vec<Vec<Inline>>,
  pub rows: Vec<Vec<Vec<Inline>>>,
}

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct CellHeader {
  pub header: bool,
  pub scope: HeaderScope,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum HeaderScope {
  Auto,
  Row,
  Column,
  RowGroup,
  ColumnGroup,
  Unknown,
}

impl HeaderScope {
  pub fn as_str(self) -> &'static str {
    match self {
      Self::Auto => "auto",
      Self::Row => "row",
      Self::Column => "col",
      Self::RowGroup => "rowgroup",
      Self::ColumnGroup => "colgroup",
      Self::Unknown => "unknown",
    }
  }
}

#[derive(Clone, Debug, PartialEq, Eq, Hash, Default)]
pub struct Marks {
  pub bold: bool,
  pub italic: bool,
  pub strike: bool,
  pub link: Option<Link>,
}

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct Link {
  pub href: String,
  pub title: Option<String>,
  /// Authored reference syntax, not part of the resolved link's semantics.
  pub reference: Option<Reference>,
}

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct Reference {
  pub kind: ReferenceKind,
  pub label: String,
  pub text_source: String,
  /// Identifies one occurrence, shared by all differently formatted child runs.
  pub source_id: usize,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum ReferenceKind {
  Full,
  Collapsed,
  Shortcut,
  /// `[[note]]`: `label` is the target (`note#heading`), `text_source` the
  /// whole authored inner text, alias included.
  Wiki,
}

impl ReferenceKind {
  pub fn as_str(self) -> &'static str {
    match self {
      Self::Full => "full",
      Self::Collapsed => "collapsed",
      Self::Shortcut => "shortcut",
      Self::Wiki => "wiki",
    }
  }
}

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct ImageAltSource {
  pub source: String,
  pub original: String,
}

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub enum Inline {
  Text {
    text: String,
    marks: Marks,
  },
  Code {
    text: String,
    marks: Marks,
  },
  HardBreak {
    marks: Marks,
  },
  /// `$...$` (inline) or `$$...$$` (display) math. `source` is the authored
  /// spelling, delimiters included, so an unedited formula saves byte-identical.
  Math {
    tex: String,
    display: bool,
    source: String,
    marks: Marks,
  },
  SoftBreak {
    marks: Marks,
  },
  Image {
    src: String,
    alt: String,
    title: Option<String>,
    marks: Marks,
    alt_source: Option<ImageAltSource>,
    reference: Option<Reference>,
  },
  /// `[^label]`, numbered like its definition. Export parse only, as
  /// `Block::FootnoteDefinition`.
  FootnoteReference {
    label: String,
    number: usize,
    marks: Marks,
  },
}

impl Inline {
  pub fn marks(&self) -> &Marks {
    match self {
      Inline::Text { marks, .. }
      | Inline::Code { marks, .. }
      | Inline::HardBreak { marks }
      | Inline::SoftBreak { marks }
      | Inline::Math { marks, .. }
      | Inline::Image { marks, .. }
      | Inline::FootnoteReference { marks, .. } => marks,
    }
  }

  pub fn plain(&self) -> String {
    match self {
      Inline::Text { text, .. } | Inline::Code { text, .. } => text.clone(),
      Inline::Math { tex, .. } => tex.clone(),
      Inline::HardBreak { .. } | Inline::SoftBreak { .. } => "\n".to_string(),
      Inline::Image { alt, .. } => alt.clone(),
      // Not part of the text: a heading's id and title leave it out, as in HTML.
      Inline::FootnoteReference { .. } => String::new(),
    }
  }
}

impl Block {
  /// Plain text of the block, used by search, outline and the native view.
  pub fn plain_text(&self) -> String {
    let mut out = String::new();
    self.push_plain(&mut out);
    out
  }

  fn push_plain(&self, out: &mut String) {
    match self {
      Block::Paragraph(inlines) | Block::Heading { content: inlines, .. } => push_inlines(inlines, out),
      Block::BlockQuote(blocks) => {
        for block in blocks {
          block.push_plain(out);
          out.push('\n');
        }
      }
      Block::List(list) => {
        for item in &list.items {
          for block in item {
            block.push_plain(out);
            out.push('\n');
          }
        }
      }
      Block::Table(table) => {
        for cell in &table.header {
          push_inlines(cell, out);
          out.push('\t');
        }
        for row in &table.rows {
          out.push('\n');
          for cell in row {
            push_inlines(cell, out);
            out.push('\t');
          }
        }
      }
      Block::CodeBlock { text, .. } | Block::RawSource(text) => out.push_str(text),
      Block::HorizontalRule => {}
      Block::FootnoteDefinition { blocks, .. } => {
        for block in blocks {
          block.push_plain(out);
          out.push('\n');
        }
      }
    }
  }
}

fn push_inlines(inlines: &[Inline], out: &mut String) {
  for inline in inlines {
    match inline {
      Inline::Text { text, .. } | Inline::Code { text, .. } => out.push_str(text),
      Inline::Math { tex, .. } => out.push_str(tex),
      Inline::HardBreak { .. } | Inline::SoftBreak { .. } => out.push('\n'),
      Inline::Image { alt, .. } => out.push_str(alt),
      Inline::FootnoteReference { .. } => {}
    }
  }
}

/// Append text into the last `Text` run when marks match, so an edit does not
/// explode the model into one run per character.
pub fn push_text(inlines: &mut Vec<Inline>, text: &str, marks: &Marks) {
  if text.is_empty() {
    return;
  }
  if let Some(Inline::Text { text: last, marks: last_marks }) = inlines.last_mut() {
    if last_marks == marks {
      last.push_str(text);
      return;
    }
  }
  inlines.push(Inline::Text { text: text.to_string(), marks: marks.clone() });
}

impl Document {
  pub fn plain_text(&self) -> String {
    self.segments.iter().map(|segment| segment.block.plain_text()).collect::<Vec<_>>().join("\n")
  }
}
