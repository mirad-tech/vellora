//! HTML export of a whole document.
//!
//! pulldown-cmark writes the HTML with the reading view's extensions (tables,
//! strikethrough, task lists, math) plus footnotes. A leading YAML header is
//! skipped, raw HTML is written as authored and every heading gets an `id`.
//!
//! Three things are not finished here because the Qt shell owns how they look:
//! formulas (drawn by its math renderer), fenced code (coloured like the
//! reading view) and images (embedded or linked by the export settings). They
//! come out as separate [`Part`]s between the HTML around them, in document
//! order. [`HtmlExport::to_html`] joins them with a plain default for each, which
//! is also what the snapshot tests check.

use pulldown_cmark::{CodeBlockKind, CowStr, Event, Options, Parser, Tag, TagEnd};

use crate::parse::frontmatter_end_line;

/// A piece of the exported body, in document order.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Part {
  /// Finished HTML.
  Html(String),
  /// `$tex$` (inline) or `$$tex$$` (display).
  Math { tex: String, display: bool },
  /// A fenced or indented code block; `language` is the info string's first word.
  Code { text: String, language: String },
  /// A Markdown image. `src` is the destination as authored.
  Image { src: String, alt: String, title: String },
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct HtmlExport {
  /// Plain text of the first heading, if any.
  pub title: Option<String>,
  pub parts: Vec<Part>,
}

impl HtmlExport {
  /// The body with every part in its default form: `<pre><code>` for code,
  /// `<span class="math …">` with the TeX for formulas and `<img>` for images.
  pub fn to_html(&self) -> String {
    let mut out = String::new();
    for part in &self.parts {
      match part {
        Part::Html(html) => out.push_str(html),
        Part::Math { tex, display } => {
          out.push_str(if *display {
            "<span class=\"math math-display\">"
          } else {
            "<span class=\"math math-inline\">"
          });
          escape_html(&mut out, tex);
          out.push_str("</span>");
        }
        Part::Code { text, language } => {
          out.push_str("<pre><code");
          if !language.is_empty() {
            out.push_str(" class=\"language-");
            escape_html(&mut out, language);
            out.push('"');
          }
          out.push('>');
          escape_html(&mut out, text);
          out.push_str("</code></pre>");
        }
        Part::Image { src, alt, title } => {
          out.push_str("<img src=\"");
          escape_html(&mut out, src);
          out.push_str("\" alt=\"");
          escape_html(&mut out, alt);
          if !title.is_empty() {
            out.push_str("\" title=\"");
            escape_html(&mut out, title);
          }
          out.push_str("\" />");
        }
      }
    }
    out
  }
}

/// The Markdown extensions of the export: the reading view's, plus footnotes.
pub fn options() -> Options {
  Options::ENABLE_TABLES
    | Options::ENABLE_STRIKETHROUGH
    | Options::ENABLE_TASKLISTS
    | Options::ENABLE_FOOTNOTES
    | Options::ENABLE_MATH
}

// Placeholders for the parts the shell finishes. Noncharacters: they never
// stand for text, so any in the document are replaced before parsing.
const OPEN: char = '\u{FDD0}';
const CLOSE: char = '\u{FDD1}';

/// Exports `source` (the document's text, any line endings).
pub fn export(source: &str) -> HtmlExport {
  let normalized = source.replace("\r\n", "\n").replace('\r', "\n");
  let content = normalized.strip_prefix('\u{feff}').unwrap_or(&normalized);
  let lines: Vec<&str> = content.split('\n').collect();
  let skip = frontmatter_end_line(&lines);
  let body = if skip > 0 { lines[skip..].join("\n") } else { content.to_string() };
  let body = body.replace([OPEN, CLOSE], "\u{FFFD}");

  let mut specials: Vec<Part> = Vec::new();
  let mut events: Vec<Event> = Vec::new();
  let mut title: Option<String> = None;
  let mut ids = std::collections::HashMap::<String, usize>::new();
  // Index in `events` of the open heading and the text read so far.
  let mut heading: Option<(usize, String)> = None;
  let mut parser = Parser::new_ext(&body, options());

  let marker =
    |specials: &Vec<Part>| -> CowStr<'static> { format!("{OPEN}{}{CLOSE}", specials.len()).into() };

  while let Some(event) = parser.next() {
    match event {
      Event::Start(Tag::Heading { level, id, classes, attrs }) => {
        heading = Some((events.len(), String::new()));
        events.push(Event::Start(Tag::Heading { level, id, classes, attrs }));
      }
      Event::End(TagEnd::Heading(level)) => {
        if let Some((index, text)) = heading.take() {
          let text = text.trim().to_string();
          let id = unique_id(&mut ids, heading_id(&text));
          if title.is_none() && !text.is_empty() {
            title = Some(text);
          }
          if let Event::Start(Tag::Heading { level, classes, attrs, .. }) = std::mem::replace(
            &mut events[index],
            Event::Start(Tag::Heading { level, id: None, classes: Vec::new(), attrs: Vec::new() }),
          ) {
            events[index] = Event::Start(Tag::Heading { level, id: Some(id.into()), classes, attrs });
          }
        }
        events.push(Event::End(TagEnd::Heading(level)));
      }
      Event::Start(Tag::CodeBlock(kind)) => {
        let language = match &kind {
          CodeBlockKind::Fenced(info) => info.split_whitespace().next().unwrap_or("").to_string(),
          CodeBlockKind::Indented => String::new(),
        };
        let mut text = String::new();
        for inner in parser.by_ref() {
          match inner {
            Event::Text(value) => text.push_str(&value),
            Event::End(TagEnd::CodeBlock) => break,
            _ => {}
          }
        }
        // A block: the line break keeps the HTML after it on a line of its own.
        events.push(Event::Html(format!("{}\n", marker(&specials)).into()));
        specials.push(Part::Code { text, language });
      }
      Event::Start(Tag::Image { dest_url, title: image_title, .. }) => {
        let mut alt = String::new();
        let mut depth = 1usize;
        for inner in parser.by_ref() {
          match inner {
            Event::Start(_) => depth += 1,
            Event::End(_) => {
              depth -= 1;
              if depth == 0 {
                break;
              }
            }
            Event::Text(value)
            | Event::Code(value)
            | Event::InlineMath(value)
            | Event::DisplayMath(value) => alt.push_str(&value),
            Event::SoftBreak | Event::HardBreak => alt.push(' '),
            _ => {}
          }
        }
        if let Some((_, text)) = heading.as_mut() {
          text.push_str(&alt);
        }
        events.push(Event::InlineHtml(marker(&specials)));
        specials.push(Part::Image { src: dest_url.to_string(), alt, title: image_title.to_string() });
      }
      Event::InlineMath(_) | Event::DisplayMath(_) => {
        let display = matches!(event, Event::DisplayMath(_));
        let (Event::InlineMath(tex) | Event::DisplayMath(tex)) = event else { unreachable!() };
        if let Some((_, text)) = heading.as_mut() {
          text.push_str(&tex);
        }
        events.push(Event::InlineHtml(marker(&specials)));
        specials.push(Part::Math { tex: tex.to_string(), display });
      }
      Event::Text(ref value) | Event::Code(ref value) => {
        if let Some((_, text)) = heading.as_mut() {
          text.push_str(value);
        }
        events.push(event);
      }
      Event::SoftBreak | Event::HardBreak => {
        if let Some((_, text)) = heading.as_mut() {
          text.push(' ');
        }
        events.push(event);
      }
      other => events.push(other),
    }
  }

  let mut html = String::with_capacity(body.len() + body.len() / 2);
  pulldown_cmark::html::push_html(&mut html, events.into_iter());
  HtmlExport { title, parts: split_parts(&html, specials) }
}

/// Cuts the rendered HTML at each placeholder and puts the part it stands for there.
fn split_parts(html: &str, specials: Vec<Part>) -> Vec<Part> {
  let mut specials: Vec<Option<Part>> = specials.into_iter().map(Some).collect();
  let mut parts = Vec::new();
  let mut rest = html;
  while let Some(start) = rest.find(OPEN) {
    let after = &rest[start + OPEN.len_utf8()..];
    let Some(end) = after.find(CLOSE) else { break };
    let Some(part) =
      after[..end].parse::<usize>().ok().and_then(|i| specials.get_mut(i)).and_then(Option::take)
    else {
      break;
    };
    if start > 0 {
      parts.push(Part::Html(rest[..start].to_string()));
    }
    parts.push(part);
    rest = &after[end + CLOSE.len_utf8()..];
  }
  if !rest.is_empty() {
    parts.push(Part::Html(rest.to_string()));
  }
  parts
}

/// The anchor of a heading, as the outline names it in the app (MainWindow::refreshOutline):
/// lower case, letters, digits, `_` and `-` only, spaces as `-`, prefixed `heading-`.
pub fn heading_id(text: &str) -> String {
  let mut id = String::new();
  let mut dash = false;
  for ch in text.trim().chars().flat_map(char::to_lowercase) {
    if ch.is_whitespace() || ch == '-' {
      dash = true;
    } else if ch.is_alphanumeric() || ch == '_' {
      if dash && !id.is_empty() {
        id.push('-');
      }
      dash = false;
      id.push(ch);
    }
  }
  if id.is_empty() {
    id.push_str("heading");
  }
  format!("heading-{id}")
}

fn unique_id(seen: &mut std::collections::HashMap<String, usize>, id: String) -> String {
  let count = seen.entry(id.clone()).or_insert(0);
  *count += 1;
  if *count > 1 {
    format!("{id}-{count}")
  } else {
    id
  }
}

/// Escapes text for an HTML element or a double-quoted attribute.
pub fn escape_html(out: &mut String, text: &str) {
  for ch in text.chars() {
    match ch {
      '&' => out.push_str("&amp;"),
      '<' => out.push_str("&lt;"),
      '>' => out.push_str("&gt;"),
      '"' => out.push_str("&quot;"),
      _ => out.push(ch),
    }
  }
}

#[cfg(test)]
mod tests {
  use super::*;

  #[test]
  fn heading_ids_follow_the_outline() {
    assert_eq!(heading_id("Hello, World!"), "heading-hello-world");
    assert_eq!(heading_id("  多 个   空格 "), "heading-多-个-空格");
    assert_eq!(heading_id("a -- b"), "heading-a-b");
    assert_eq!(heading_id("!!!"), "heading-heading");
    let doc = export("# A\n\n# A\n");
    let html = doc.to_html();
    assert!(html.contains("id=\"heading-a\""), "{html}");
    assert!(html.contains("id=\"heading-a-2\""), "{html}");
  }

  #[test]
  fn placeholders_in_the_text_cannot_pose_as_parts() {
    let doc = export("x \u{FDD0}0\u{FDD1} $y$\n");
    assert_eq!(doc.parts.iter().filter(|p| matches!(p, Part::Math { .. })).count(), 1);
    assert!(!doc.to_html().contains('\u{FDD0}'));
  }
}
