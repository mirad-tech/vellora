//! Vellora native Markdown engine.
//!
//! * `parse` turns Markdown bytes into a neutral document model while retaining
//!   the source bytes of every top-level block.
//! * `edit::splice_markdown` splices edited block strings directly into the
//!   original source so untouched blocks stay byte-identical.
//!
//! No HTML/CSS renderer is involved in reading: parsing produces semantic
//! blocks, and the native view consumes those blocks directly. `html` writes
//! HTML only for the "Export as HTML" command.

pub mod anchor;
pub mod edit;
pub mod html;
pub mod image_transfer;
pub mod model;
pub mod outline;
pub mod parse;
pub mod preview;
pub mod wikilink;

pub use edit::splice_markdown;
pub use model::{
  Alignment, Block, Document, ImageAltSource, Inline, Link, List, Marks, Reference, ReferenceKind, Segment,
  Table,
};
pub use parse::parse;

/// The first line break decides, so a file with mixed endings keeps them as they were.
/// A file whose only breaks are CR (classic Mac) keeps CR.
pub fn document_line_ending(source: &str) -> &'static str {
  match source.find('\n') {
    Some(index) if index > 0 && source.as_bytes()[index - 1] == b'\r' => "\r\n",
    None if source.contains('\r') => "\r",
    _ => "\n",
  }
}
