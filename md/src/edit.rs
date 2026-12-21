//! Source-preserving block splicing for the editor.

use std::{
  ops::Range,
  sync::{Arc, Mutex},
};

fn validate_indices(segment_count: usize, edits: &[(usize, String)]) -> Result<(), &'static str> {
  let mut seen = std::collections::HashSet::new();
  for (index, _) in edits {
    if *index >= segment_count {
      return Err("segment index is out of range");
    }
    if !seen.insert(*index) {
      return Err("duplicate segment index");
    }
  }
  Ok(())
}

// This is a memoized pure parser result, not a document/session state. A hit
// requires every source byte to match; no path, hash, or caller-supplied range
// can authorize reuse. One entry holds at most 8 MiB source + 8 MiB ranges.
const SPLICE_CACHE_SOURCE_LIMIT: usize = 8 * 1024 * 1024;
const SPLICE_CACHE_RANGE_LIMIT: usize = 8 * 1024 * 1024;
struct SpliceSource {
  source: Box<str>,
  ranges: Box<[Range<usize>]>,
}
static SPLICE_SOURCE_CACHE: Mutex<Option<Arc<SpliceSource>>> = Mutex::new(None);

fn splice_source(
  source: &str,
  cache: &Mutex<Option<Arc<SpliceSource>>>,
) -> Result<Arc<SpliceSource>, &'static str> {
  let cacheable_source = source.len() <= SPLICE_CACHE_SOURCE_LIMIT;
  if cacheable_source {
    let guard = cache.lock().unwrap_or_else(|poisoned| poisoned.into_inner());
    if let Some(entry) = guard.as_ref().filter(|entry| entry.source.as_ref() == source) {
      return Ok(Arc::clone(entry));
    }
  }
  // Parse outside the mutex. Concurrent calls own their immutable snapshots,
  // so a later cache replacement never changes the ranges used by this call.
  let document = crate::parse(source);
  let mut ranges = Vec::with_capacity(document.segments.len());
  let mut offset: usize = 0;
  for segment in &document.segments {
    let end = offset.checked_add(segment.source.len()).ok_or("invalid source boundary")?;
    if source.get(offset..end) != Some(segment.source.as_str()) {
      return Err("parsed source boundaries do not match input");
    }
    ranges.push(offset..end);
    offset = end;
  }
  if offset != source.len() {
    return Err("parsed source boundaries do not cover input");
  }
  let entry = Arc::new(SpliceSource { source: source.into(), ranges: ranges.into_boxed_slice() });
  if cacheable_source && entry.ranges.len() <= SPLICE_CACHE_RANGE_LIMIT / std::mem::size_of::<Range<usize>>()
  {
    *cache.lock().unwrap_or_else(|poisoned| poisoned.into_inner()) = Some(Arc::clone(&entry));
  }
  Ok(entry)
}

/// Splices caller-authored Markdown without a lossy AST export. Existing segment
/// boundaries (including an absent final newline) belong to the original file.
pub fn splice_markdown(source: &str, edits: &[(usize, String)]) -> Result<String, &'static str> {
  if edits.is_empty() {
    return Ok(source.to_string());
  }
  let snapshot = splice_source(source, &SPLICE_SOURCE_CACHE)?;
  validate_indices(snapshot.ranges.len(), edits)?;
  let replacements: std::collections::HashMap<_, _> =
    edits.iter().map(|(index, text)| (*index, text)).collect();
  let ending = crate::document_line_ending(source);
  // One piece per original segment; `changed` marks a piece whose bytes differ
  // from the original (a replacement or a removal).
  let mut pieces: Vec<(String, bool)> = Vec::with_capacity(snapshot.ranges.len());
  for (index, range) in snapshot.ranges.iter().enumerate() {
    let original = &snapshot.source[range.clone()];
    let Some(text) = replacements.get(&index) else {
      pieces.push((original.to_string(), false));
      continue;
    };
    if text.is_empty() {
      pieces.push((String::new(), true));
      continue;
    }
    if text.as_str() == original {
      pieces.push((original.to_string(), false));
      continue;
    }
    let mut piece = String::new();
    let normalized = text.replace("\r\n", "\n").replace('\r', "\n");
    let body = normalized.trim_end_matches('\n');
    piece.push_str(&body.replace('\n', ending));
    let suffix_start = original.trim_end_matches([' ', '\t', '\r', '\n']).len();
    let suffix = &original[suffix_start..];
    if let Some(newline) = suffix.find(['\r', '\n']) {
      piece.push_str(&suffix[newline..]);
    } else if index + 1 < snapshot.ranges.len() {
      piece.push_str(ending);
      piece.push_str(ending);
    }
    pieces.push((piece, true));
  }
  // When every block after the last one kept is removed (select all and type,
  // or deleting the closing blocks), the kept block ends the file: it takes the
  // file's own last line break instead of the blank line that separated it
  // from the next block.
  if let Some(last) = pieces.iter().rposition(|(piece, _)| !piece.is_empty()) {
    if last + 1 < pieces.len() {
      let final_original = &snapshot.source[snapshot.ranges[snapshot.ranges.len() - 1].clone()];
      let file_end = &final_original[final_original.trim_end_matches(['\r', '\n']).len()..];
      let piece = &mut pieces[last];
      // Strip trailing line breaks and whitespace-only separator lines while
      // keeping trailing spaces that belong to the last content line.
      let tail_start = piece.0.trim_end_matches([' ', '\t', '\r', '\n']).len();
      let body =
        piece.0[tail_start..].find(['\r', '\n']).map_or(piece.0.len(), |newline| tail_start + newline);
      piece.0.truncate(body);
      piece.0.push_str(file_end);
      piece.1 = true;
    }
  }
  keep_block_boundaries(&mut pieces, ending);
  let mut output = String::with_capacity(source.len());
  for (piece, _) in &pieces {
    output.push_str(piece);
  }
  // The byte order mark belongs to the file, not to the first block: replacing
  // or removing that block keeps it.
  if source.starts_with(BOM) && !output.is_empty() && !output.starts_with(BOM) {
    output.insert(0, BOM);
  }
  Ok(output)
}

const BOM: char = '\u{feff}';

/// A replacement reuses the old segment's trailing line break, which is only
/// one `\n` after a heading or a code fence. Markdown text there would make the
/// next block a lazy continuation (or a setext underline) of the new one, and
/// a removed segment can leave two blocks touching the same way. Every boundary
/// next to a changed piece is checked by parsing just the two neighbours; a
/// blank line is added only where the boundary would otherwise disappear and
/// the blank line actually keeps it, so untouched boundaries keep their bytes.
fn keep_block_boundaries(pieces: &mut [(String, bool)], ending: &str) {
  let mut previous: Option<usize> = None;
  let mut changed_between = false;
  for index in 0..pieces.len() {
    if pieces[index].0.is_empty() {
      changed_between |= pieces[index].1;
      continue;
    }
    if let Some(before) = previous {
      let touched = changed_between || pieces[before].1 || pieces[index].1;
      if touched {
        let (survives, before_count) = parse_boundary(&pieces[before].0, &pieces[index].0);
        if !survives {
          let mut separated = pieces[before].0.clone();
          if !separated.ends_with(['\r', '\n']) {
            separated.push_str(ending);
          }
          separated.push_str(ending);
          // A blank line cannot split two lists of the same kind or an indented
          // continuation; there it would only turn a tight list loose, so the
          // boundary is left as it was.
          let (separated_survives, separated_count) = parse_boundary(&separated, &pieces[index].0);
          if separated_survives || separated_count > before_count {
            pieces[before].0 = separated;
          }
        }
      }
    }
    previous = Some(index);
    changed_between = false;
  }
}

/// Parses `first` followed by `second`, returning whether a segment still
/// starts where `second` begins and the total segment count.
fn parse_boundary(first: &str, second: &str) -> (bool, usize) {
  let segments = crate::parse(&format!("{first}{second}")).segments;
  let mut offset = 0usize;
  let survives = first.ends_with(['\r', '\n'])
    && segments.iter().any(|segment| {
      let at_boundary = offset == first.len();
      offset += segment.source.len();
      at_boundary
    });
  (survives, segments.len())
}

#[cfg(test)]
mod splice_cache_tests {
  use super::*;
  #[test]
  fn exact_source_cache_never_reuses_other_sources_and_snapshots_survive_replacement() {
    let cache = Mutex::new(None);
    let a = splice_source("# one\n\nbody\n", &cache).unwrap();
    let again = splice_source("# one\n\nbody\n", &cache).unwrap();
    assert!(Arc::ptr_eq(&a, &again));
    let b = splice_source("# two\n\nbody\n", &cache).unwrap();
    assert!(!Arc::ptr_eq(&a, &b)); // same byte length is not a valid cache key
    assert_eq!(&a.source[a.ranges[0].clone()], "# one\n\n");
    assert_eq!(&b.source[b.ranges[0].clone()], "# two\n\n");
    assert!(!Arc::ptr_eq(&a, &splice_source(&a.source, &cache).unwrap()));
  }

  #[test]
  fn oversized_source_is_not_retained_in_cache() {
    let cache = Mutex::new(None);
    let small = splice_source("small", &cache).unwrap();
    let large = "x".repeat(SPLICE_CACHE_SOURCE_LIMIT + 1);
    let parsed = splice_source(&large, &cache).unwrap();
    assert_eq!(&*parsed.source, large);
    assert!(Arc::ptr_eq(&small, cache.lock().unwrap().as_ref().unwrap()));
  }

  #[test]
  fn interleaved_and_threaded_sources_keep_unicode_crlf_and_atomic_validation() {
    let sources = ["# 中文😀\r\n\r\nbody\r\n", "different\n\nlast", "", "é\r\n"];
    std::thread::scope(|scope| {
      for source in sources {
        scope.spawn(move || {
          for _ in 0..20 {
            let edit = vec![(0, "changed😀".to_string())];
            let first = splice_markdown(source, &edit).unwrap();
            assert!(splice_markdown(source, &[(0, "x".into()), (999, "y".into())]).is_err());
            assert!(splice_markdown(source, &[(0, "x".into()), (0, "y".into())]).is_err());
            assert_eq!(splice_markdown(source, &edit).unwrap(), first);
            assert_eq!(splice_markdown(source, &[]).unwrap(), source);
            assert!(first.starts_with("changed😀"));
            if source.ends_with("\r\n") {
              assert!(first.ends_with("\r\n"));
            }
          }
        });
      }
    });
  }
}
