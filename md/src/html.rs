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

use std::ops::Range;

use pulldown_cmark::{CodeBlockKind, CowStr, Event, Options, Tag, TagEnd};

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
  /// A whole `src` attribute of a sanitized HTML image. Keep the other attributes intact.
  ImageSource(String),
  /// One `srcset` attribute, in candidate order (URL, optional descriptor).
  ImageSourceSet(Vec<(String, String)>),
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
        Part::ImageSource(src) => {
          out.push_str(" src=\"");
          escape_html(&mut out, src);
          out.push('"');
        }
        Part::ImageSourceSet(candidates) => {
          out.push_str(" srcset=\"");
          for (i, (url, descriptor)) in candidates.iter().enumerate() {
            if i > 0 {
              out.push_str(", ");
            }
            escape_html(&mut out, url);
            if !descriptor.is_empty() {
              out.push(' ');
              escape_html(&mut out, descriptor);
            }
          }
          out.push('"');
        }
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
          // A blocked source is left out, not written as src="".
          out.push_str("<img");
          if !src.is_empty() {
            out.push_str(" src=\"");
            escape_html(&mut out, src);
            out.push('"');
          }
          out.push_str(" alt=\"");
          escape_html(&mut out, alt);
          out.push('"');
          if !title.is_empty() {
            out.push_str(" title=\"");
            escape_html(&mut out, title);
            out.push('"');
          }
          out.push_str(" />");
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
// stand for text, so any in the input or decoded from entities are replaced.
const OPEN: char = '\u{FDD0}';
const CLOSE: char = '\u{FDD1}';

fn scrub_markers(value: CowStr<'_>) -> CowStr<'_> {
  if value.contains([OPEN, CLOSE]) {
    value.replace([OPEN, CLOSE], "\u{FFFD}").into()
  } else {
    value
  }
}

/// Exports `source` (the document's text, any line endings), numbering its
/// headings on its own.
pub fn export(source: &str) -> HtmlExport {
  export_with_outline(source, &[])
}

struct CalloutSpec {
  slug: &'static str,
  title: &'static str,
  icon: &'static str,
}

/// Lucide icons (ISC licence), matching `DocumentView::paintCalloutIcon`:
/// info, lightbulb, message-square-warning, triangle-alert, octagon-alert.
fn callout_spec(kind: &str) -> Option<CalloutSpec> {
  if kind.eq_ignore_ascii_case("note") {
    Some(CalloutSpec {
      slug: "note",
      title: "Note",
      icon: r#"<circle cx="12" cy="12" r="10"/><path d="M12 16v-4"/><path d="M12 8h.01"/>"#,
    })
  } else if kind.eq_ignore_ascii_case("tip") {
    Some(CalloutSpec {
      slug: "tip",
      title: "Tip",
      icon: r#"<path d="M15 14c.2-1 .7-1.7 1.5-2.5 1-.9 1.5-2.2 1.5-3.5A6 6 0 0 0 6 8c0 1 .2 2.2 1.5 3.5.7.7 1.3 1.5 1.5 2.5"/><path d="M9 18h6"/><path d="M10 22h4"/>"#,
    })
  } else if kind.eq_ignore_ascii_case("important") {
    Some(CalloutSpec {
      slug: "important",
      title: "Important",
      icon: r#"<path d="M21 15a2 2 0 0 1-2 2H7l-4 4V5a2 2 0 0 1 2-2h14a2 2 0 0 1 2 2z"/><path d="M12 7v2"/><path d="M12 13h.01"/>"#,
    })
  } else if kind.eq_ignore_ascii_case("warning") {
    Some(CalloutSpec {
      slug: "warning",
      title: "Warning",
      icon: r#"<path d="m21.73 18-8-14a2 2 0 0 0-3.48 0l-8 14A2 2 0 0 0 4 21h16a2 2 0 0 0 1.73-3"/><path d="M12 9v4"/><path d="M12 17h.01"/>"#,
    })
  } else if kind.eq_ignore_ascii_case("caution") {
    Some(CalloutSpec {
      slug: "caution",
      title: "Caution",
      icon: r#"<path d="M12 16h.01"/><path d="M12 8v4"/><path d="M15.312 2a2 2 0 0 1 1.414.586l4.688 4.688A2 2 0 0 1 22 8.688v6.624a2 2 0 0 1-.586 1.414l-4.688 4.688a2 2 0 0 1-1.414.586H8.688a2 2 0 0 1-1.414-.586l-4.688-4.688A2 2 0 0 1 2 15.312V8.688a2 2 0 0 1 .586-1.414l4.688-4.688A2 2 0 0 1 8.688 2z"/>"#,
    })
  } else {
    None
  }
}

struct DetectedCallout {
  spec: CalloutSpec,
  /// Index in `raw_events` of the first event not yet consumed.
  next_index: usize,
  /// Any trailing custom-title text from the last consumed `Event::Text` and
  /// its byte range in `body`.
  tail: Option<(String, Range<usize>)>,
}

/// Detects an Obsidian/GitHub callout opening at `quote_index` (`Start(BlockQuote)`):
/// its first block must be a paragraph whose leading plain text is `[!TYPE][+-]?`
/// followed by whitespace or the end of the first line (matching `DocumentView`).
fn detect_callout(raw_events: &[(Event<'_>, Range<usize>)], quote_index: usize) -> Option<DetectedCallout> {
  if !matches!(raw_events.get(quote_index + 1), Some((Event::Start(Tag::Paragraph), _))) {
    return None;
  }
  // pulldown-cmark may split `[` / `!NOTE` / `]` across adjacent `Event::Text`
  // events because `[` is a potential link delimiter. Collect consecutive plain
  // text events long enough to hold `[!important]+` + boundary char.
  let mut combined = String::new();
  let mut end_idx = quote_index + 2;
  let mut pieces: Vec<(usize, usize, Range<usize>)> = Vec::new();
  while let Some((Event::Text(piece), range)) = raw_events.get(end_idx) {
    let start_in_combined = combined.len();
    combined.push_str(piece);
    pieces.push((end_idx, start_in_combined, range.clone()));
    end_idx += 1;
    if combined.len() >= 16 {
      break;
    }
  }
  let rest = combined.strip_prefix("[!")?;
  let close = rest.find(']')?;
  let spec = callout_spec(&rest[..close])?;
  let mut marker_len = 2 + close + 1;
  if combined.as_bytes().get(marker_len).is_some_and(|b| *b == b'+' || *b == b'-') {
    marker_len += 1;
  }
  let after = &combined[marker_len..];
  if after.is_empty() {
    if !matches!(
      raw_events.get(end_idx),
      Some((Event::SoftBreak | Event::HardBreak | Event::End(TagEnd::Paragraph), _))
    ) {
      return None;
    }
    return Some(DetectedCallout { spec, next_index: end_idx, tail: None });
  }
  if !after.chars().next().is_some_and(char::is_whitespace) {
    return None;
  }
  let trimmed = after.trim_start();
  let title_offset = combined.len() - trimmed.len();
  // Locate which collected `Event::Text` owns `title_offset` so any wiki link
  // on the title line keeps its exact byte range in `body`.
  for &(ev_idx, start_in_combined, ref range) in &pieces {
    let Event::Text(piece) = &raw_events[ev_idx].0 else { unreachable!() };
    let piece_end = start_in_combined + piece.len();
    if title_offset < piece_end {
      let local = title_offset - start_in_combined;
      let tail_text = piece[local..].to_string();
      let tail_range = if raw_events[ev_idx].1.len() == piece.len() {
        (range.start + local)..range.end
      } else {
        range.clone()
      };
      return Some(DetectedCallout {
        spec,
        next_index: ev_idx + 1,
        tail: (!tail_text.is_empty()).then_some((tail_text, tail_range)),
      });
    }
  }
  Some(DetectedCallout { spec, next_index: end_idx, tail: None })
}

enum CalloutState {
  InTitle { has_custom: bool, default_title: &'static str, inline_depth: usize },
  InFirstParagraphBody,
  AfterFirstParagraph,
}

fn touches_span(spans: &[Range<usize>], range: &Range<usize>) -> bool {
  let index = spans.partition_point(|span| span.end <= range.start);
  spans.get(index).is_some_and(|span| span.start < range.end)
}

/// The anchor `[[#heading]]` points at, as the app and the PDF resolve it: a
/// heading with that text first, then an outline id written out
/// (`[[#heading-总览-2]]`), then the text after a `heading-` prefix.
fn resolve_heading_target(outline: &[(String, String)], heading: &str) -> String {
  let base = base_id(heading);
  if let Some((_, id)) = outline.iter().find(|(candidate, _)| *candidate == base) {
    return id.clone();
  }
  let trimmed = heading.trim();
  if let Some((_, id)) = outline.iter().find(|(_, id)| id.eq_ignore_ascii_case(trimmed)) {
    return id.clone();
  }
  const PREFIX: &str = "heading-";
  if trimmed.get(..PREFIX.len()).is_some_and(|head| head.eq_ignore_ascii_case(PREFIX)) {
    let stripped_base = base_id(&trimmed[PREFIX.len()..]);
    return outline
      .iter()
      .find(|(_, id)| *id == stripped_base)
      .or_else(|| outline.iter().find(|(candidate, _)| *candidate == stripped_base))
      .map(|(_, id)| id.clone())
      .unwrap_or(stripped_base);
  }
  base
}

fn push_text_with_wikilinks<'a>(
  text: CowStr<'a>,
  range: Range<usize>,
  body: &str,
  wiki_spans: &[Range<usize>],
  outline: &[(String, String)],
  heading: &mut Option<(usize, String)>,
  events: &mut Vec<Event<'a>>,
) {
  if !touches_span(wiki_spans, &range) {
    let value = scrub_markers(text);
    if let Some((_, heading_text)) = heading.as_mut() {
      heading_text.push_str(&value);
    }
    events.push(Event::Text(value));
    return;
  }
  let literal = body.get(range.clone()) == Some(text.as_ref());
  let mut at = range.start;
  let mut index = wiki_spans.partition_point(|span| span.end <= range.start);
  while let Some(span) = wiki_spans.get(index) {
    if span.start >= range.end {
      break;
    }
    if span.start > at && literal {
      let plain = scrub_markers(body[at..span.start].to_string().into());
      if let Some((_, heading_text)) = heading.as_mut() {
        heading_text.push_str(&plain);
      }
      events.push(Event::Text(plain));
    }
    if span.start >= range.start {
      let inner = &body[span.start + 2..span.end - 2];
      if let Some(target) = crate::wikilink::parse_inner(inner) {
        let display = scrub_markers(target.display(inner).into());
        if let Some((_, heading_text)) = heading.as_mut() {
          heading_text.push_str(&display);
        }
        let mut html = String::new();
        if target.note.is_empty() {
          if let Some(heading_ref) = &target.heading {
            let anchor = resolve_heading_target(outline, heading_ref);
            html.push_str("<a class=\"wiki-link\" href=\"#");
            escape_html(&mut html, &anchor);
            html.push_str("\">");
            escape_html(&mut html, &display);
            html.push_str("</a>");
          }
        } else {
          html.push_str("<span class=\"wiki-link\">");
          escape_html(&mut html, &display);
          html.push_str("</span>");
        }
        if !html.is_empty() {
          events.push(Event::InlineHtml(html.into()));
        }
      }
    }
    at = span.end.min(range.end).max(at);
    index += 1;
  }
  if at < range.end && literal {
    let plain = scrub_markers(body[at..range.end].to_string().into());
    if let Some((_, heading_text)) = heading.as_mut() {
      heading_text.push_str(&plain);
    }
    events.push(Event::Text(plain));
  }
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
  // Outermost blockquote callout state (nested quotes stay plain blockquotes).
  let mut quote_depth = 0usize;
  let mut callout: Option<CalloutState> = None;
  // Consecutive lines of an HTML block, cleaned as one piece.
  let mut html_block = String::new();
  let mut blocked_images = 0;
  let masked = crate::parse::mask_display_math(&body);
  let raw_events: Vec<(Event, Range<usize>)> = crate::parse::math_events(&body, &masked, options());
  let wiki_spans = crate::wikilink::spans(&body, &raw_events);

  let marker =
    |specials: &Vec<Part>| -> CowStr<'static> { format!("{OPEN}{}{CLOSE}", specials.len()).into() };

  let mut index = 0usize;
  while index < raw_events.len() {
    if !html_block.is_empty() && !matches!(raw_events[index].0, Event::Html(_)) {
      events.push(Event::Html(
        clean_html(&std::mem::take(&mut html_block), Some(&mut ids), &mut blocked_images, &mut specials)
          .into(),
      ));
    }
    if matches!(raw_events[index].0, Event::Start(Tag::BlockQuote(_))) {
      quote_depth += 1;
      if quote_depth == 1 {
        if let Some(detected) = detect_callout(&raw_events, index) {
          events.push(Event::Html(
            format!(
              "<div class=\"callout callout-{}\">\n<div class=\"callout-title\">\
               <svg class=\"callout-icon\" xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\" \
               width=\"16\" height=\"16\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\" \
               stroke-linecap=\"round\" stroke-linejoin=\"round\" aria-hidden=\"true\">{}</svg><span>",
              detected.spec.slug, detected.spec.icon
            )
            .into(),
          ));
          let mut has_custom = false;
          if let Some((tail_text, tail_range)) = detected.tail {
            has_custom = !tail_text.trim().is_empty();
            push_text_with_wikilinks(
              tail_text.into(),
              tail_range,
              &body,
              &wiki_spans,
              outline,
              &mut heading,
              &mut events,
            );
          }
          callout =
            Some(CalloutState::InTitle { has_custom, default_title: detected.spec.title, inline_depth: 0 });
          index = detected.next_index;
          continue;
        }
      }
      events.push(raw_events[index].0.clone());
      index += 1;
      continue;
    }

    let (event, range) = (raw_events[index].0.clone(), raw_events[index].1.clone());
    index += 1;
    match event {
      Event::End(TagEnd::BlockQuote(kind)) => {
        if quote_depth == 1 && callout.take().is_some() {
          events.push(Event::Html("</div>\n".into()));
        } else {
          events.push(Event::End(TagEnd::BlockQuote(kind)));
        }
        quote_depth = quote_depth.saturating_sub(1);
      }
      Event::End(TagEnd::Paragraph) => match callout {
        Some(CalloutState::InTitle { has_custom, default_title, .. }) => {
          if !has_custom {
            events.push(Event::Text(default_title.into()));
          }
          events.push(Event::Html("</span></div>\n".into()));
          callout = Some(CalloutState::AfterFirstParagraph);
        }
        Some(CalloutState::InFirstParagraphBody) => {
          events.push(Event::Html("</p>\n".into()));
          callout = Some(CalloutState::AfterFirstParagraph);
        }
        _ => events.push(Event::End(TagEnd::Paragraph)),
      },
      Event::Html(raw) => html_block.push_str(&raw),
      Event::InlineHtml(raw) => {
        if let Some(CalloutState::InTitle { has_custom, .. }) = callout.as_mut() {
          *has_custom = true;
        }
        events.push(Event::InlineHtml(clean_html(&raw, None, &mut blocked_images, &mut specials).into()))
      }
      Event::Start(Tag::Link { link_type, dest_url, title, id }) => {
        if let Some(CalloutState::InTitle { has_custom, inline_depth, .. }) = callout.as_mut() {
          *has_custom = true;
          *inline_depth += 1;
        }
        let keep = safe_link(&dest_url);
        links.push(keep);
        if keep {
          events.push(Event::Start(Tag::Link {
            link_type,
            dest_url: scrub_markers(dest_url),
            title: scrub_markers(title),
            id: scrub_markers(id),
          }));
        }
      }
      Event::End(TagEnd::Link) => {
        if let Some(CalloutState::InTitle { inline_depth, .. }) = callout.as_mut() {
          *inline_depth = inline_depth.saturating_sub(1);
        }
        if links.pop().unwrap_or(true) {
          events.push(Event::End(TagEnd::Link));
        }
      }
      Event::Start(Tag::Heading { level, id, classes, attrs }) => {
        heading = Some((events.len(), String::new()));
        events.push(Event::Start(Tag::Heading { level, id, classes, attrs }));
      }
      Event::End(TagEnd::Heading(level)) => {
        if let Some((heading_index, text)) = heading.take() {
          let text = text.trim().to_string();
          let id = ids.assign(&text);
          if title.is_none() && !text.is_empty() {
            title = Some(text);
          }
          if let Event::Start(Tag::Heading { level, classes, attrs, .. }) = std::mem::replace(
            &mut events[heading_index],
            Event::Start(Tag::Heading { level, id: None, classes: Vec::new(), attrs: Vec::new() }),
          ) {
            events[heading_index] = Event::Start(Tag::Heading { level, id: Some(id.into()), classes, attrs });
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
        while index < raw_events.len() {
          let inner = &raw_events[index].0;
          index += 1;
          match inner {
            Event::Text(value) => text.push_str(value),
            Event::End(TagEnd::CodeBlock) => break,
            _ => {}
          }
        }
        // A block: the line break keeps the HTML after it on a line of its own.
        events.push(Event::Html(format!("{}\n", marker(&specials)).into()));
        specials.push(Part::Code { text, language });
      }
      Event::Start(Tag::Image { dest_url, title: image_title, .. }) => {
        if let Some(CalloutState::InTitle { has_custom, .. }) = callout.as_mut() {
          *has_custom = true;
        }
        let mut alt = String::new();
        let mut depth = 1usize;
        while index < raw_events.len() {
          let inner = &raw_events[index].0;
          index += 1;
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
            | Event::DisplayMath(value) => alt.push_str(value),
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
        if let Some(CalloutState::InTitle { has_custom, .. }) = callout.as_mut() {
          *has_custom = true;
        }
        let display = matches!(event, Event::DisplayMath(_));
        let (Event::InlineMath(tex) | Event::DisplayMath(tex)) = event else { unreachable!() };
        if let Some((_, text)) = heading.as_mut() {
          text.push_str(&tex);
        }
        events.push(Event::InlineHtml(marker(&specials)));
        specials.push(Part::Math { tex: tex.to_string(), display });
      }
      Event::Text(value) => {
        if let Some(CalloutState::InTitle { has_custom, .. }) = callout.as_mut() {
          if !value.trim().is_empty() {
            *has_custom = true;
          }
        }
        push_text_with_wikilinks(value, range, &body, &wiki_spans, outline, &mut heading, &mut events);
      }
      Event::Code(value) => {
        if let Some(CalloutState::InTitle { has_custom, .. }) = callout.as_mut() {
          *has_custom = true;
        }
        let value = scrub_markers(value);
        if let Some((_, text)) = heading.as_mut() {
          text.push_str(&value);
        }
        events.push(Event::Code(value));
      }
      Event::FootnoteReference(name) => {
        if let Some(CalloutState::InTitle { has_custom, .. }) = callout.as_mut() {
          *has_custom = true;
        }
        events.push(Event::FootnoteReference(scrub_markers(name)));
      }
      Event::Start(Tag::FootnoteDefinition(name)) => {
        events.push(Event::Start(Tag::FootnoteDefinition(scrub_markers(name))));
      }
      Event::SoftBreak | Event::HardBreak => {
        if let Some(CalloutState::InTitle { has_custom, default_title, inline_depth }) = callout {
          if inline_depth == 0 {
            if !has_custom {
              events.push(Event::Text(default_title.into()));
            }
            events.push(Event::Html("</span></div>\n<p>".into()));
            callout = Some(CalloutState::InFirstParagraphBody);
            continue;
          }
        }
        if let Some((_, text)) = heading.as_mut() {
          text.push(' ');
        }
        events.push(event);
      }
      Event::Start(tag) => {
        if let Some(CalloutState::InTitle { has_custom, inline_depth, .. }) = callout.as_mut() {
          *has_custom = true;
          *inline_depth += 1;
        }
        events.push(Event::Start(tag));
      }
      Event::End(tag) => {
        if let Some(CalloutState::InTitle { inline_depth, .. }) = callout.as_mut() {
          *inline_depth = inline_depth.saturating_sub(1);
        }
        events.push(Event::End(tag));
      }
      other => events.push(other),
    }
  }

  if !html_block.is_empty() {
    events
      .push(Event::Html(clean_html(&html_block, Some(&mut ids), &mut blocked_images, &mut specials).into()));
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

  /// Records an authored HTML heading id and advances past its matching
  /// outline slot so later headings with the same text stay aligned.
  fn consume_named(&mut self, id: &str, text: &str) {
    if !id.is_empty() {
      self.anchors.reserve(id);
    }
    let base = base_id(text);
    if let Some(offset) = self.outline[self.next..].iter().position(|(candidate, _)| *candidate == base) {
      self.next += offset + 1;
    }
  }
}

/// Cuts the rendered HTML at each placeholder and puts the part it stands for there.
fn split_parts(html: &str, specials: Vec<Part>) -> Vec<Part> {
  let mut specials: Vec<Option<Part>> = specials.into_iter().map(Some).collect();
  let mut parts: Vec<Part> = Vec::new();
  let mut pending_html = String::new();
  let mut rest = html;
  while let Some(start) = rest.find(OPEN) {
    let after = &rest[start + OPEN.len_utf8()..];
    let matched = after.find(CLOSE).and_then(|end| {
      let part =
        after[..end].parse::<usize>().ok().and_then(|i| specials.get_mut(i)).and_then(Option::take)?;
      Some((end, part))
    });
    if let Some((end, part)) = matched {
      pending_html.push_str(&rest[..start]);
      if !pending_html.is_empty() {
        parts.push(Part::Html(std::mem::take(&mut pending_html)));
      }
      parts.push(part);
      rest = &after[end + CLOSE.len_utf8()..];
    } else {
      // Never abort the rest of the document on a stray non-placeholder marker.
      pending_html.push_str(&rest[..start]);
      pending_html.push('\u{FFFD}');
      rest = after;
    }
  }
  pending_html.push_str(rest);
  if !pending_html.is_empty() {
    parts.push(Part::Html(pending_html));
  }
  parts
}

fn cleaned_url(url: &str) -> String {
  url.trim_start_matches(|c: char| c <= ' ').chars().filter(|c| !matches!(c, '\t' | '\n' | '\r')).collect()
}

/// The scheme of a URL as a browser reads it (it ignores tabs and line breaks
/// anywhere and leading spaces and control characters), lower case; `None`
/// for a relative URL.
fn scheme(url: &str) -> Option<String> {
  let cleaned = cleaned_url(url);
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
      cleaned_url(url).get(5..11).is_some_and(|kind| kind.eq_ignore_ascii_case("image/"))
    }
    Some(_) => false,
  }
}

/// Tags an exported page must not act on: what the reading view shows as
/// source ([`crate::preview`]), plus those that load, redirect, rebase or
/// close the outer export wrapper.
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
        | "html"
        | "head"
        | "body"
        | "main"
    )
    || !name.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-')
}

/// Inline CSS without external resource fetches (`url(...)`, `@import`, legacy `expression(...)`).
fn safe_style(value: &str) -> bool {
  let mut stripped = String::with_capacity(value.len());
  let bytes = value.as_bytes();
  let mut i = 0;
  while i < bytes.len() {
    if i + 1 < bytes.len() && bytes[i] == b'/' && bytes[i + 1] == b'*' {
      i += 2;
      while i + 1 < bytes.len() && !(bytes[i] == b'*' && bytes[i + 1] == b'/') {
        i += 1;
      }
      i = (i + 2).min(bytes.len());
      continue;
    }
    let b = bytes[i];
    if !b.is_ascii_whitespace() && b != b'\\' {
      stripped.push(b.to_ascii_lowercase() as char);
    }
    i += 1;
  }
  !stripped.contains("url(") && !stripped.contains("expression(") && !stripped.contains("@import")
}

/// Attributes that name an image to load.
fn is_image_source_attribute(name: &str) -> bool {
  matches!(name, "src" | "srcset" | "poster" | "lowsrc" | "dynsrc" | "background")
}

// HTML collects a URL up to ASCII whitespace. Only trailing commas or a
// comma after the descriptor separate candidates; data URLs contain commas.
fn image_candidates(mut rest: &str) -> impl Iterator<Item = (&str, &str)> {
  let space = |c: char| matches!(c, ' ' | '\t' | '\n' | '\r' | '\x0c');
  std::iter::from_fn(move || {
    rest = rest.trim_start_matches(|c| space(c) || c == ',');
    if rest.is_empty() {
      return None;
    }
    let end = rest.find(space).unwrap_or(rest.len());
    let token = &rest[..end];
    rest = &rest[end..];
    if token.ends_with(',') {
      return Some((token.trim_end_matches(','), ""));
    }
    let (descriptor, tail) = rest.split_once(',').unwrap_or((rest, ""));
    rest = tail;
    Some((token, descriptor.trim_matches(space)))
  })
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
    _ if is_image_source_attribute(name) => safe_image_source(value),
    "href" | "xlink:href" | "action" | "formaction" | "cite" | "longdesc" | "ping" | "data" | "codebase"
    | "usemap" | "manifest" => safe_link(value),
    "style" => safe_style(value),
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
/// An HTML block's export, matching the reading view's preview: the content
/// of a `<script>`, `<style>` or other tag the preview drops is left out with
/// its tags when the block shows anything else. A block of nothing but such
/// tags is shown as its source, as the reading view shows it.
fn clean_html(
  raw: &str,
  ids: Option<&mut HeadingIds>,
  blocked_images: &mut usize,
  specials: &mut Vec<Part>,
) -> String {
  let mut probe_images = 0;
  let base = specials.len();
  let (probe, dropped) = clean_html_with(raw, None, &mut probe_images, true, specials);
  // With nothing dropped, suppressing changed nothing; a block left empty by
  // dropping is shown as its source instead.
  let suppress = !dropped || shows_something(&probe);
  match ids {
    None if suppress => {
      *blocked_images += probe_images;
      probe
    }
    ids => {
      specials.truncate(base);
      clean_html_with(raw, ids, blocked_images, suppress, specials).0
    }
  }
}

/// Whether cleaned HTML has visible text or an image.
fn shows_something(html: &str) -> bool {
  let mut in_tag = false;
  for ch in html.chars() {
    match ch {
      '<' => in_tag = true,
      '>' => in_tag = false,
      c if !in_tag && !c.is_whitespace() => return true,
      _ => {}
    }
  }
  html.contains("<img")
}

fn clean_html_with(
  raw: &str,
  ids: Option<&mut HeadingIds>,
  blocked_images: &mut usize,
  suppress: bool,
  specials: &mut Vec<Part>,
) -> (String, bool) {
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
    authored_id: Option<String>,
  }
  struct Cleaner<'s, 'o> {
    specials: RefCell<&'s mut Vec<Part>>,
    out: RefCell<String>,
    ids: RefCell<Option<&'s mut HeadingIds<'o>>>,
    heading: RefCell<Option<Heading>>,
    blocked_images: std::cell::Cell<usize>,
    // Dropping what the preview drops: the open dropped tags, innermost last.
    suppress: bool,
    suppressed: RefCell<Vec<String>>,
    // Whether a tag the preview drops was met (and dropped with what it holds).
    dropped: std::cell::Cell<bool>,
  }
  // Where the tokenizer reads what follows a raw-text tag up to its end tag.
  fn raw_kind(name: &str) -> TokenSinkResult<()> {
    match name {
      "script" => TokenSinkResult::RawData(RawKind::ScriptData),
      "style" | "xmp" | "iframe" | "noembed" | "noframes" => TokenSinkResult::RawData(RawKind::Rawtext),
      "textarea" | "title" => TokenSinkResult::RawData(RawKind::Rcdata),
      "plaintext" => TokenSinkResult::Plaintext,
      _ => TokenSinkResult::Continue,
    }
  }
  impl TokenSink for Cleaner<'_, '_> {
    type Handle = ();
    fn process_token(&self, token: Token, _: u64) -> TokenSinkResult<()> {
      let mut out = self.out.borrow_mut();
      let mut heading = self.heading.borrow_mut();
      if self.suppress {
        let mut suppressed = self.suppressed.borrow_mut();
        match &token {
          Token::TagToken(tag) => {
            let name: &str = &tag.name;
            let dangerous = crate::preview::is_dangerous_html_tag(name);
            if !suppressed.is_empty() {
              if tag.kind == TagKind::EndTag && suppressed.last().map(String::as_str) == Some(name) {
                suppressed.pop();
              } else if tag.kind == TagKind::StartTag && dangerous && !tag.self_closing && name != "embed" {
                suppressed.push(name.to_string());
                return raw_kind(name);
              }
              return TokenSinkResult::Continue;
            }
            if dangerous {
              self.dropped.set(true);
              if tag.kind == TagKind::StartTag && !tag.self_closing && name != "embed" {
                suppressed.push(name.to_string());
                return raw_kind(name);
              }
              return TokenSinkResult::Continue;
            }
          }
          Token::CharacterTokens(_) | Token::NullCharacterToken | Token::CommentToken(_)
            if !suppressed.is_empty() =>
          {
            return TokenSinkResult::Continue;
          }
          _ => {}
        }
      }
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
              return raw_kind(name);
            }
            return TokenSinkResult::Continue;
          }
          out.push('<');
          if end {
            if let Some(open) = heading.take_if(|open| open.name == name) {
              if let Some(ids) = self.ids.borrow_mut().as_mut() {
                if let Some(authored) = open.authored_id {
                  ids.consume_named(&authored, open.text.trim());
                } else {
                  let mut attribute = String::from(" id=\"");
                  escape_html(&mut attribute, &ids.assign(open.text.trim()));
                  attribute.push('"');
                  out.insert_str(open.at, &attribute);
                }
              }
            }
            out.push('/');
            out.push_str(name);
            out.push('>');
            return TokenSinkResult::Continue;
          }
          out.push_str(name);
          let at = out.len();
          let mut authored_id: Option<String> = None;
          let mut blocked = false;
          for attr in &tag.attrs {
            let key: &str = &attr.name.local;
            if key == "srcset" {
              if matches!(name, "source" | "img") {
                let mut candidates = Vec::new();
                for (url, descriptor) in image_candidates(&attr.value) {
                  if safe_image_source(url) {
                    candidates.push((url.to_owned(), descriptor.to_owned()));
                  } else {
                    blocked = true;
                  }
                }
                if !candidates.is_empty() {
                  let mut parts = self.specials.borrow_mut();
                  out.push_str(&format!("{OPEN}{}{CLOSE}", parts.len()));
                  parts.push(Part::ImageSourceSet(candidates));
                }
              }
              continue;
            }
            if !keep_attribute(key, &attr.value) {
              blocked |= is_image_source_attribute(key);
              continue;
            }
            if key == "id" && authored_id.is_none() {
              authored_id = Some(attr.value.to_string());
            }
            if name == "img" && key == "src" && !attr.value.is_empty() {
              let mut parts = self.specials.borrow_mut();
              out.push_str(&format!("{OPEN}{}{CLOSE}", parts.len()));
              parts.push(Part::ImageSource(attr.value.to_string()));
              continue;
            }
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
            *heading = Some(Heading { name: name.to_string(), at, text: String::new(), authored_id });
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
          if text.contains([OPEN, CLOSE]) {
            out.push_str(&text.replace([OPEN, CLOSE], "\u{FFFD}"));
          } else {
            out.push_str(&text);
          }
          out.push_str("-->");
        }
        _ => {}
      }
      TokenSinkResult::Continue
    }
  }

  let cleaner = Cleaner {
    specials: RefCell::new(specials),
    out: RefCell::new(String::with_capacity(raw.len() + 16)),
    ids: RefCell::new(ids),
    heading: RefCell::new(None),
    blocked_images: std::cell::Cell::new(0),
    suppress,
    suppressed: RefCell::new(Vec::new()),
    dropped: std::cell::Cell::new(false),
  };
  let tokenizer = Tokenizer::new(cleaner, TokenizerOpts::default());
  let input = BufferQueue::default();
  input.push_back(raw.into());
  let _ = tokenizer.feed(&input);
  tokenizer.end();
  *blocked_images += tokenizer.sink.blocked_images.get();
  (tokenizer.sink.out.into_inner(), tokenizer.sink.dropped.get())
}

/// Escapes text for an HTML element or a double-quoted attribute.
pub fn escape_html(out: &mut String, text: &str) {
  for ch in text.chars() {
    match ch {
      '&' => out.push_str("&amp;"),
      '<' => out.push_str("&lt;"),
      '>' => out.push_str("&gt;"),
      '"' => out.push_str("&quot;"),
      OPEN | CLOSE => out.push('\u{FFFD}'),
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
  fn dropped_tags_leave_no_text_beside_other_content() {
    let html = export(concat!(
      "<script>alert('xss')</script><a href=\"javascript:x()\">危险链接</a> <b>安全粗体</b>\n\n",
      "<div>前<style>p{}</style>后<iframe src=\"https://e.com\">框</iframe></div>\n",
    ))
    .to_html();
    assert!(!html.contains("alert"), "{html}");
    assert!(!html.contains("&lt;script"), "{html}");
    assert!(html.contains("<a>危险链接</a> <b>安全粗体</b>"), "{html}");
    assert!(html.contains("<div>前后</div>"), "{html}");
    assert!(!html.contains("p{}") && !html.contains("框"), "{html}");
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
    assert!(html.contains("<img alt=\"img\" />"), "{html}");
    assert!(!html.contains("src=\"\""), "{html}");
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
    // Character entities decoding to OPEN/CLOSE must not break later parts or inject into attributes.
    let entity_doc = export(
      "a &#xFDD0; b $y$\n\n<div title=\"&#xFDD0;0&#xFDD1;\">hi</div>\n\n![](<x onmouseover=alert(1)>)\n",
    );
    assert_eq!(entity_doc.parts.iter().filter(|p| matches!(p, Part::Math { .. })).count(), 1);
    assert_eq!(entity_doc.parts.iter().filter(|p| matches!(p, Part::Image { .. })).count(), 1);
    let rendered = entity_doc.to_html();
    assert!(!rendered.contains('\u{FDD0}') && !rendered.contains('\u{FDD1}'), "{rendered}");
    assert!(!rendered.contains("<div title=\"<img"), "{rendered}");
    assert!(rendered.contains("title=\"\u{FFFD}0\u{FFFD}\""), "{rendered}");
  }

  #[test]
  fn style_urls_and_wrapper_tags_are_blocked() {
    let html = export(concat!(
      "<div style=\"background:url(file:///etc/passwd)\">a</div>\n\n",
      "<span style=\"color: red\">b</span>\n\n",
      "</main></body></html>\n",
    ))
    .to_html();
    assert!(!html.contains("url("), "{html}");
    assert!(html.contains("style=\"color: red\""), "{html}");
    assert!(!html.contains("</main>"), "{html}");
    assert!(html.contains("&lt;/main&gt;"), "{html}");
  }

  #[test]
  fn authored_html_heading_id_keeps_following_outline_aligned() {
    let outline = [
      ("heading-a".to_string(), "heading-a".to_string()),
      ("heading-a".to_string(), "heading-a-2".to_string()),
    ];
    let html = export_with_outline("<h1 id=\"own\">A</h1>\n\n# A\n", &outline).to_html();
    assert!(html.contains("<h1 id=\"own\">A</h1>"), "{html}");
    assert!(html.contains("<h1 id=\"heading-a-2\">A</h1>"), "{html}");
  }

  #[test]
  fn markdown_between_rules_is_not_mistaken_for_yaml() {
    let quote = export("---\n> Tip: keep me\n---\nBody\n").to_html();
    assert!(quote.contains("Tip: keep me"), "{quote}");
    let bold = export("---\n**Note:** keep me\n---\nBody\n").to_html();
    assert!(bold.contains("Note:"), "{bold}");
  }

  #[test]
  fn callouts_render_as_obsidian_cards() {
    let md = concat!(
      "> [!NOTE]\n> 第一段。\n>\n> ```rust\n> fn main() {}\n> ```\n\n",
      "> [!tip]+ 自定义 **标题** 与 `code`\n> 正文。\n\n",
      "> [!IMPORTANT]\n\n",
      "> [!WARNING] [bad](javascript:alert(1)) 安全标题\n> 内容。\n\n",
      "> [!caution]-\n> 小心。\n\n",
      "> > [!NOTE]\n> > 嵌套引用不是 callout。\n\n",
      "> **[!NOTE]**\n> 带格式标记不是 callout。\n\n",
      "> [!NOTE]紧贴文字\n> 无空格不是 callout。\n",
    );
    let html = export(md).to_html();
    assert!(html.contains("<div class=\"callout callout-note\">"), "{html}");
    assert!(html.contains("<span>Note</span></div>\n<p>第一段。</p>"), "{html}");
    assert!(
      html.contains("<pre><code class=\"language-rust\">fn main() {}\n</code></pre>\n</div>"),
      "{html}"
    );
    assert!(html.contains("<div class=\"callout callout-tip\">"), "{html}");
    assert!(html.contains("<span>自定义 <strong>标题</strong> 与 <code>code</code></span></div>"), "{html}");
    assert!(html.contains("<div class=\"callout callout-important\">"), "{html}");
    assert!(html.contains("<span>Important</span></div>\n</div>"), "{html}");
    assert!(html.contains("<div class=\"callout callout-warning\">"), "{html}");
    assert!(!html.contains("javascript:"), "{html}");
    assert!(html.contains("<span>bad 安全标题</span></div>"), "{html}");
    assert!(html.contains("<div class=\"callout callout-caution\">"), "{html}");
    assert!(html.contains("<span>Caution</span></div>\n<p>小心。</p>"), "{html}");
    assert!(html.contains("<blockquote>\n<blockquote>\n<p>[!NOTE]"), "{html}");
    assert!(html.contains("<blockquote>\n<p><strong>[!NOTE]</strong>"), "{html}");
    assert!(html.contains("<blockquote>\n<p>[!NOTE]紧贴文字"), "{html}");
  }

  #[test]
  fn callout_marker_followed_by_ideographic_space() {
    // U+3000 after the marker separates like a space: alone it leaves the
    // default title, before a title it is not part of it.
    let html = export("> [!NOTE]\u{3000}\n> 正文。\n\n> [!TIP]\u{3000}全角标题\n> 内容。\n").to_html();
    assert!(html.contains("<span>Note</span></div>\n<p>正文。</p>"), "{html}");
    assert!(html.contains("<span>全角标题</span></div>"), "{html}");
    assert!(!html.contains("<span>\u{3000}"), "{html}");
  }

  #[test]
  fn wiki_links_to_written_out_heading_ids() {
    let md = concat!(
      "# 总览\n\n# 总览\n\n# heading-intro\n\n",
      "[[#heading-总览]] [[#heading-总览-2|第二个]] [[#HEADING-总览-2|大写]] [[#heading-intro|字面]]\n",
    );
    let outline = [
      (base_id("总览"), "heading-总览".to_string()),
      (base_id("总览"), "heading-总览-2".to_string()),
      (base_id("heading-intro"), "heading-heading-intro".to_string()),
    ];
    let html = export_with_outline(md, &outline).to_html();
    assert!(html.contains("href=\"#heading-总览\">#heading-总览</a>"), "{html}");
    assert!(html.contains("href=\"#heading-总览-2\">第二个</a>"), "{html}");
    assert!(html.contains("href=\"#heading-总览-2\">大写</a>"), "{html}");
    // A heading whose text itself starts with `heading-` keeps its own id.
    assert!(html.contains("<h1 id=\"heading-heading-intro\">heading-intro</h1>"), "{html}");
    assert!(html.contains("href=\"#heading-heading-intro\">字面</a>"), "{html}");
    assert!(!html.contains("href=\"#heading-heading-总览"), "{html}");

    // Without an outline the prefix is still read as an id, not as text.
    let html = export("# 总览\n\n# 总览\n\n[[#heading-总览-2|第二个]]\n").to_html();
    assert!(html.contains("<h1 id=\"heading-总览-2\">总览</h1>"), "{html}");
    assert!(html.contains("href=\"#heading-总览-2\">第二个</a>"), "{html}");
  }

  #[test]
  fn wiki_links_render_display_and_heading_anchors() {
    let md = concat!(
      "# 第一节 [[目标|章节别名]]\n\n",
      "看 [[note]]、[[note|我的别名]]、[[dir/other#子节]]、[[#第一节 章节别名]]、[[#第一节 章节别名|跳回顶部]]。\n\n",
      "代码里 `[[not-a-link]]` 保持原样。\n\n",
      "| 列 |\n|---|\n| [[表内\\|别名]] |\n\n",
      "转义 [[a<script>b</script>]]。\n\n特殊字符 [[a < b & \"c\"]]。\n",
    );
    let outline = [(base_id("第一节 章节别名"), "heading-第一节-章节别名".to_string())];
    let doc = export_with_outline(md, &outline);
    let html = doc.to_html();
    assert_eq!(doc.title.as_deref(), Some("第一节 章节别名"));
    assert!(
      html
        .contains("<h1 id=\"heading-第一节-章节别名\">第一节 <span class=\"wiki-link\">章节别名</span></h1>"),
      "{html}"
    );
    assert!(html.contains("<span class=\"wiki-link\">note</span>"), "{html}");
    assert!(html.contains("<span class=\"wiki-link\">我的别名</span>"), "{html}");
    assert!(html.contains("<span class=\"wiki-link\">dir/other#子节</span>"), "{html}");
    assert!(
      html.contains("<a class=\"wiki-link\" href=\"#heading-第一节-章节别名\">#第一节 章节别名</a>"),
      "{html}"
    );
    assert!(html.contains("<a class=\"wiki-link\" href=\"#heading-第一节-章节别名\">跳回顶部</a>"), "{html}");
    assert!(html.contains("<code>[[not-a-link]]</code>"), "{html}");
    assert!(html.contains("<td><span class=\"wiki-link\">别名</span></td>"), "{html}");
    assert!(!html.contains("<script>"), "{html}");
    assert!(html.contains("&lt;script&gt;"), "{html}");
    assert!(html.contains("<span class=\"wiki-link\">a &lt; b &amp; &quot;c&quot;</span>"), "{html}");
  }
}
