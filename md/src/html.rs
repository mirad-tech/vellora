//! HTML export of a whole document.
//!
//! pulldown-cmark writes the HTML with the reading view's extensions (tables,
//! strikethrough, task lists, math) plus footnotes. A leading YAML header is
//! skipped and every heading gets the outline's `id` ([`crate::anchor`]).
//!
//! The file may be opened in a browser by someone other than its author, so
//! nothing in it runs: raw HTML is kept but tags that run or load things are
//! written as visible text (as the reading view shows them as source),
//! `on*` attributes are dropped, and links and image sources keep only http,
//! https, mailto, `#` and relative targets ([`safe_link`]).
//!
//! Three things are not finished here because the Qt shell owns how they look:
//! formulas (drawn by its math renderer), fenced code (coloured like the
//! reading view) and images (embedded or linked by the export settings). They
//! come out as separate [`Part`]s between the HTML around them, in document
//! order. [`HtmlExport::to_html`] joins them with a plain default for each, which
//! is also what the snapshot tests check.

use pulldown_cmark::{CodeBlockKind, CowStr, Event, Options, Parser, Tag, TagEnd};

use crate::anchor::{base_id, Anchors};
use crate::parse::yaml_header_end_line;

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
  /// Images whose source was left out as unsafe or unsupported (a scheme
  /// other than http, https or `data:image/`, which includes a Windows drive
  /// path such as `C:/a.png`): Markdown images and raw HTML image attributes.
  /// The app tells the user how many did not make it into the file.
  pub blocked_images: usize,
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

/// Exports `source` (the document's text, any line endings), numbering its
/// headings on its own.
pub fn export(source: &str) -> HtmlExport {
  export_with_outline(source, &[])
}

/// Exports `source` with the heading ids of the app's outline, in order, as
/// `(base_id(text), id)` pairs: `#id` links then reach the same heading in the
/// app, the HTML and the PDF. Each heading takes the next outline id made from
/// the same text; one the outline lacks (none does in ordinary Markdown) gets
/// a fresh id that no outline id uses.
pub fn export_with_outline(source: &str, outline: &[(String, String)]) -> HtmlExport {
  let normalized = source.replace("\r\n", "\n").replace('\r', "\n");
  let content = normalized.strip_prefix('\u{feff}').unwrap_or(&normalized);
  let lines: Vec<&str> = content.split('\n').collect();
  let skip = yaml_header_end_line(&lines);
  let body = if skip > 0 { lines[skip..].join("\n") } else { content.to_string() };
  let body = body.replace([OPEN, CLOSE], "\u{FFFD}");

  let mut specials: Vec<Part> = Vec::new();
  let mut events: Vec<Event> = Vec::new();
  let mut title: Option<String> = None;
  let mut ids = HeadingIds::new(outline);
  // Index in `events` of the open heading and the text read so far.
  let mut heading: Option<(usize, String)> = None;
  // Whether each open link was kept (an unsafe target keeps only its text).
  let mut links: Vec<bool> = Vec::new();
  // Consecutive lines of an HTML block, cleaned as one piece.
  let mut html_block = String::new();
  let mut blocked_images = 0;
  let mut parser = Parser::new_ext(&body, options());

  let marker =
    |specials: &Vec<Part>| -> CowStr<'static> { format!("{OPEN}{}{CLOSE}", specials.len()).into() };

  while let Some(event) = parser.next() {
    if !html_block.is_empty() && !matches!(event, Event::Html(_)) {
      events.push(Event::Html(
        clean_html(&std::mem::take(&mut html_block), Some(&mut ids), &mut blocked_images).into(),
      ));
    }
    match event {
      Event::Html(raw) => html_block.push_str(&raw),
      Event::InlineHtml(raw) => {
        events.push(Event::InlineHtml(clean_html(&raw, None, &mut blocked_images).into()))
      }
      Event::Start(Tag::Link { link_type, dest_url, title, id }) => {
        let keep = safe_link(&dest_url);
        links.push(keep);
        if keep {
          events.push(Event::Start(Tag::Link { link_type, dest_url, title, id }));
        }
      }
      Event::End(TagEnd::Link) => {
        if links.pop().unwrap_or(true) {
          events.push(Event::End(TagEnd::Link));
        }
      }
      Event::Start(Tag::Heading { level, id, classes, attrs }) => {
        heading = Some((events.len(), String::new()));
        events.push(Event::Start(Tag::Heading { level, id, classes, attrs }));
      }
      Event::End(TagEnd::Heading(level)) => {
        if let Some((index, text)) = heading.take() {
          let text = text.trim().to_string();
          let id = ids.assign(&text);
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
        let src = if safe_image_source(&dest_url) {
          dest_url.to_string()
        } else {
          blocked_images += 1;
          String::new()
        };
        specials.push(Part::Image { src, alt, title: image_title.to_string() });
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

  if !html_block.is_empty() {
    events.push(Event::Html(clean_html(&html_block, Some(&mut ids), &mut blocked_images).into()));
  }

  let mut html = String::with_capacity(body.len() + body.len() / 2);
  pulldown_cmark::html::push_html(&mut html, events.into_iter());
  HtmlExport { title, parts: split_parts(&html, specials), blocked_images }
}

/// Hands out heading ids in document order: the outline's when it has one
/// for the same text, otherwise a fresh one no outline id uses.
struct HeadingIds<'a> {
  outline: &'a [(String, String)],
  next: usize,
  anchors: Anchors,
}

impl<'a> HeadingIds<'a> {
  fn new(outline: &'a [(String, String)]) -> Self {
    let mut anchors = Anchors::default();
    for (_, id) in outline {
      anchors.reserve(id);
    }
    HeadingIds { outline, next: 0, anchors }
  }

  fn assign(&mut self, text: &str) -> String {
    let base = base_id(text);
    match self.outline[self.next..].iter().position(|(candidate, _)| *candidate == base) {
      Some(offset) => {
        self.next += offset + 1;
        self.outline[self.next - 1].1.clone()
      }
      None => self.anchors.claim(base),
    }
  }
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

/// The scheme of a URL as a browser reads it (it ignores tabs and line breaks
/// anywhere and leading spaces and control characters), lower case; `None`
/// for a relative URL.
fn scheme(url: &str) -> Option<String> {
  let cleaned: String =
    url.trim_start_matches(|c: char| c <= ' ').chars().filter(|c| !matches!(c, '\t' | '\n' | '\r')).collect();
  let colon = cleaned.find(':')?;
  let name = &cleaned[..colon];
  let mut chars = name.chars();
  let valid = chars.next().is_some_and(|c| c.is_ascii_alphabetic())
    && chars.all(|c| c.is_ascii_alphanumeric() || matches!(c, '+' | '-' | '.'));
  valid.then(|| name.to_ascii_lowercase())
}

/// A link target the exported file may keep: http, https, mailto, a `#`
/// fragment or a relative path. Never `javascript:`, `vbscript:`, `data:`,
/// `file:` or any other scheme.
pub fn safe_link(url: &str) -> bool {
  scheme(url).is_none_or(|scheme| matches!(scheme.as_str(), "http" | "https" | "mailto"))
}

/// An image source the exported file may keep: http, https, an embedded
/// `data:image/...` or a relative path.
pub fn safe_image_source(url: &str) -> bool {
  match scheme(url) {
    None => true,
    Some(scheme) if scheme == "http" || scheme == "https" => true,
    Some(scheme) if scheme == "data" => {
      url.trim_start().get(5..11).is_some_and(|kind| kind.eq_ignore_ascii_case("image/"))
    }
    Some(_) => false,
  }
}

/// Tags an exported page must not act on: what the reading view shows as
/// source ([`crate::preview`]), plus those that load, redirect or rebase.
fn blocked_tag(name: &str) -> bool {
  crate::preview::is_dangerous_html_tag(name)
    || matches!(
      name,
      "noembed"
        | "noframes"
        | "frame"
        | "frameset"
        | "applet"
        | "base"
        | "meta"
        | "link"
        | "param"
        | "portal"
    )
    || !name.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-')
}

/// Attributes that name an image to load.
fn is_image_source_attribute(name: &str) -> bool {
  matches!(name, "src" | "srcset" | "poster" | "lowsrc" | "dynsrc" | "background")
}

/// Whether an attribute survives: no event handlers, no inline documents, and
/// only safe targets in the attributes that name one.
fn keep_attribute(name: &str, value: &str) -> bool {
  if name.is_empty()
    || name.starts_with("on")
    || name == "srcdoc"
    || !name.bytes().all(|b| b.is_ascii_alphanumeric() || matches!(b, b'-' | b'_' | b':' | b'.'))
  {
    return false;
  }
  match name {
    _ if is_image_source_attribute(name) && name != "srcset" => safe_image_source(value),
    "srcset" => {
      value.split(',').all(|candidate| candidate.split_whitespace().next().is_none_or(safe_image_source))
    }
    "href" | "xlink:href" | "action" | "formaction" | "cite" | "longdesc" | "ping" | "data" | "codebase"
    | "usemap" | "manifest" => safe_link(value),
    _ => true,
  }
}

/// Raw HTML (an HTML block or one inline tag) rewritten so that nothing in it
/// runs: blocked tags and their raw contents become visible text, event
/// handlers and unsafe targets are dropped, comments that could close early
/// are left out. Everything is written back from the tokens a browser would
/// read, so the browser reads the same tags. With `ids`, an HTML block's
/// `<h1>`...`<h6>` without an `id` gets the one the outline gives it. Each tag
/// that loses an image source attribute adds one to `blocked_images`.
fn clean_html(raw: &str, ids: Option<&mut HeadingIds>, blocked_images: &mut usize) -> String {
  use html5ever::tokenizer::states::RawKind;
  use html5ever::tokenizer::{
    BufferQueue, TagKind, Token, TokenSink, TokenSinkResult, Tokenizer, TokenizerOpts,
  };
  use std::cell::RefCell;

  // An open heading: its tag name, where its id goes, its text so far and
  // whether it has an id of its own.
  struct Heading {
    name: String,
    at: usize,
    text: String,
    named: bool,
  }
  struct Cleaner<'s, 'o> {
    out: RefCell<String>,
    ids: RefCell<Option<&'s mut HeadingIds<'o>>>,
    heading: RefCell<Option<Heading>>,
    blocked_images: std::cell::Cell<usize>,
  }
  impl TokenSink for Cleaner<'_, '_> {
    type Handle = ();
    fn process_token(&self, token: Token, _: u64) -> TokenSinkResult<()> {
      let mut out = self.out.borrow_mut();
      let mut heading = self.heading.borrow_mut();
      match token {
        Token::TagToken(tag) => {
          let name: &str = &tag.name;
          let end = tag.kind == TagKind::EndTag;
          if blocked_tag(name) {
            out.push_str(if end { "&lt;/" } else { "&lt;" });
            escape_html(&mut out, name);
            for attr in &tag.attrs {
              out.push(' ');
              escape_html(&mut out, &attr.name.local);
              out.push_str("=&quot;");
              escape_html(&mut out, &attr.value);
              out.push_str("&quot;");
            }
            out.push_str(if tag.self_closing { " /&gt;" } else { "&gt;" });
            // What follows the tag up to its end tag is its raw text.
            if !end && !tag.self_closing {
              return match name {
                "script" => TokenSinkResult::RawData(RawKind::ScriptData),
                "style" | "xmp" | "iframe" | "noembed" | "noframes" => {
                  TokenSinkResult::RawData(RawKind::Rawtext)
                }
                "textarea" | "title" => TokenSinkResult::RawData(RawKind::Rcdata),
                "plaintext" => TokenSinkResult::Plaintext,
                _ => TokenSinkResult::Continue,
              };
            }
            return TokenSinkResult::Continue;
          }
          out.push('<');
          if end {
            if heading.as_ref().is_some_and(|open| open.name == name) {
              let open = heading.take().expect("open heading");
              if let (false, Some(ids)) = (open.named, self.ids.borrow_mut().as_mut()) {
                let mut attribute = String::from(" id=\"");
                escape_html(&mut attribute, &ids.assign(open.text.trim()));
                attribute.push('"');
                out.insert_str(open.at, &attribute);
              }
            }
            out.push('/');
            out.push_str(name);
            out.push('>');
            return TokenSinkResult::Continue;
          }
          out.push_str(name);
          let at = out.len();
          let mut named = false;
          let mut blocked = false;
          for attr in &tag.attrs {
            let key: &str = &attr.name.local;
            if !keep_attribute(key, &attr.value) {
              blocked |= is_image_source_attribute(key);
              continue;
            }
            named |= key == "id";
            out.push(' ');
            out.push_str(key);
            out.push_str("=\"");
            escape_html(&mut out, &attr.value);
            out.push('"');
          }
          if blocked {
            self.blocked_images.set(self.blocked_images.get() + 1);
          }
          out.push_str(if tag.self_closing { " />" } else { ">" });
          if heading.is_none() && !tag.self_closing && matches!(name, "h1" | "h2" | "h3" | "h4" | "h5" | "h6")
          {
            *heading = Some(Heading { name: name.to_string(), at, text: String::new(), named });
          }
        }
        Token::CharacterTokens(text) => {
          if let Some(open) = heading.as_mut() {
            open.text.push_str(&text);
          }
          escape_html(&mut out, &text)
        }
        Token::NullCharacterToken => out.push('\u{FFFD}'),
        // A comment that could close early or run on is left out.
        Token::CommentToken(text)
          if !text.contains("--")
            && !text.starts_with('>')
            && !text.starts_with("->")
            && !text.ends_with('-') =>
        {
          out.push_str("<!--");
          out.push_str(&text);
          out.push_str("-->");
        }
        _ => {}
      }
      TokenSinkResult::Continue
    }
  }

  let cleaner = Cleaner {
    out: RefCell::new(String::with_capacity(raw.len() + 16)),
    ids: RefCell::new(ids),
    heading: RefCell::new(None),
    blocked_images: std::cell::Cell::new(0),
  };
  let tokenizer = Tokenizer::new(cleaner, TokenizerOpts::default());
  let input = BufferQueue::default();
  input.push_back(raw.into());
  let _ = tokenizer.feed(&input);
  tokenizer.end();
  *blocked_images += tokenizer.sink.blocked_images.get();
  tokenizer.sink.out.into_inner()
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
  fn repeated_headings_get_unused_ids() {
    let html = export("# A\n\n# A\n\n# A-2\n\n## 重复\n\n## 重复\n\n## 重复-2\n").to_html();
    for id in
      ["heading-a", "heading-a-2", "heading-a-2-2", "heading-重复", "heading-重复-2", "heading-重复-2-2"]
    {
      assert_eq!(html.matches(&format!("id=\"{id}\"")).count(), 1, "{id}: {html}");
    }
  }

  #[test]
  fn outline_ids_are_used_in_order() {
    // The outline also lists an HTML block's heading; it gets its id too.
    let outline = [
      ("heading-a".to_string(), "heading-a".to_string()),
      ("heading-a".to_string(), "heading-a-2".to_string()),
    ];
    let html = export_with_outline("<h1>A</h1>\n\n# A\n\n# B\n\n<h2 id=\"own\">C</h2>\n", &outline).to_html();
    assert!(html.contains("<h1 id=\"heading-a\">A</h1>"), "{html}");
    assert!(html.contains("<h1 id=\"heading-a-2\">A</h1>"), "{html}");
    assert!(html.contains("<h1 id=\"heading-b\">B</h1>"), "{html}");
    assert!(html.contains("<h2 id=\"own\">C</h2>"), "{html}");
  }

  #[test]
  fn link_schemes() {
    for good in [
      "https://e.com/a",
      "HTTP://e.com",
      "mailto:a@b.c",
      "#heading-x",
      "other.md",
      "../a b.md",
      "//e.com/x",
      "",
    ] {
      assert!(safe_link(good), "{good}");
    }
    for bad in [
      "javascript:alert(1)",
      "JaVaScRiPt:alert(1)",
      " java\tscript:x",
      "\u{1}javascript:x",
      "vbscript:msgbox",
      "data:text/html;base64,PHNjcmlwdD4=",
      "file:///etc/passwd",
    ] {
      assert!(!safe_link(bad), "{bad}");
    }
    assert!(safe_image_source("data:image/png;base64,AA=="));
    assert!(!safe_image_source("data:text/html,x"));
    assert!(!safe_image_source("javascript:x"));
    assert!(!safe_image_source("C:/pics/a.png"));
  }

  #[test]
  fn blocked_images_are_counted() {
    let doc = export(concat!(
      "![ok](a.png) ![web](https://e.com/b.png) ![drive](C:/pics/c.png) ![bad](javascript:x)\n\n",
      "<img src=\"C:\\pics\\d.png\" alt=\"d\">\n\n",
      "<p><img src=\"e.png\"> <img srcset=\"file:///f.png 2x\"></p>\n\n",
      "段落里 <img src=\"vbscript:x\"> 一张\n",
    ));
    assert_eq!(doc.blocked_images, 5, "{:?}", doc);
    assert_eq!(export("![a](a.png)\n\n<img src=\"b.png\">\n").blocked_images, 0);
  }

  #[test]
  fn raw_html_cannot_run() {
    let html = export(concat!(
      "<script>alert(\"raw <b>script</b>\")</script>\n\n",
      "<div onclick=\"x()\" class=\"c\"><img src=\"p.png\" onerror=\"x()\"></div>\n\n",
      "段 <span ONMOUSEOVER=\"x()\">悬停</span> <a href=\"&#106;avascript:alert(1)\">实体</a> <a href=\"https://e.com\">好</a>\n\n",
      "[js](javascript:alert(1)) [JS](JaVaScRiPt:alert(1)) [vb](vbscript:x) [data](data:text/html;base64,PHNjcmlwdD4=) ",
      "<javascript:alert(2)> [ok](https://e.com/x) [mail](mailto:a@b.c) [frag](#heading-x) [rel](other.md)\n\n",
      "![img](javascript:alert(3))\n\n",
      "<iframe src=\"https://e.com\"></iframe>\n\n<style>body{display:none}</style>\n\n<!-- 注释 -->\n",
    ))
    .to_html();
    let lower = html.to_ascii_lowercase();
    for bad in [
      "<script",
      "<iframe",
      "<style",
      " onclick=",
      " onerror=",
      " onmouseover=",
      "\"javascript:",
      "\"vbscript:",
      "\"data:text",
    ] {
      assert!(!lower.contains(bad), "{bad}: {html}");
    }
    // Shown as source, as in the reading view.
    assert!(
      html.contains("&lt;script&gt;alert(&quot;raw &lt;b&gt;script&lt;/b&gt;&quot;)&lt;/script&gt;"),
      "{html}"
    );
    assert!(html.contains("<div class=\"c\"><img src=\"p.png\"></div>"), "{html}");
    assert!(html.contains("<span>悬停</span>"), "{html}");
    assert!(html.contains("<a>实体</a>"), "{html}");
    assert!(html.contains("<a href=\"https://e.com\">好</a>"), "{html}");
    assert!(html.contains("js JS vb data"), "{html}");
    assert!(html.contains("<a href=\"https://e.com/x\">ok</a>"));
    assert!(html.contains("<a href=\"mailto:a@b.c\">mail</a>"));
    assert!(html.contains("<a href=\"#heading-x\">frag</a>"));
    assert!(html.contains("<a href=\"other.md\">rel</a>"));
    assert!(html.contains("<img src=\"\" alt=\"img\" />"), "{html}");
    assert!(html.contains("<!-- 注释 -->"));
  }

  #[test]
  fn yaml_header_only_when_it_reads_as_yaml() {
    let kept = |source: &str, marker: &str| export(source).to_html().contains(marker);
    assert!(!kept("---\ntitle: FM_A\nlist:\n  - a\n# comment\n---\n# T\n", "FM_A"));
    // A blank line after the opening rule, or text that is not YAML, is the body.
    assert!(kept("---\n\ntitle: FM_B\n---\n# T\n", "FM_B"));
    let fm3 = export("---\n# 不是元数据\n\n正文 PARA_C\n\n---\n\n后文\n").to_html();
    assert!(fm3.contains("不是元数据") && fm3.contains("PARA_C") && fm3.contains("后文"), "{fm3}");
    assert!(kept("---\n---\nBODY\n", "BODY"));
  }

  #[test]
  fn placeholders_in_the_text_cannot_pose_as_parts() {
    let doc = export("x \u{FDD0}0\u{FDD1} $y$\n");
    assert_eq!(doc.parts.iter().filter(|p| matches!(p, Part::Math { .. })).count(), 1);
    assert!(!doc.to_html().contains('\u{FDD0}'));
  }
}
