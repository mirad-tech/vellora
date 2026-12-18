//! Heading anchors: the id the outline, `#id` links, the exported HTML and the
//! exported PDF give a heading. This is the only place the rule lives; the Qt
//! shell reads the ids from the plan's outline.
//!
//! The text is NFKC-normalized and lower-cased; letters, digits and `_` are
//! kept, white space and `-` become single dashes, everything else (marks and
//! punctuation included) is dropped; the result is prefixed `heading-`. A
//! repeated id gets the first free `-2`, `-3`, ... suffix.

use std::collections::{HashMap, HashSet};

use icu_normalizer::ComposingNormalizerBorrowed;
use icu_properties::props::{GeneralCategory, GeneralCategoryGroup};
use icu_properties::CodePointMapData;

/// The id of a heading with this plain text, before repeats are told apart.
pub fn base_id(text: &str) -> String {
  let normalized = ComposingNormalizerBorrowed::new_nfkc().normalize(text);
  let categories = CodePointMapData::<GeneralCategory>::new();
  let mut id = String::new();
  let mut dash = false;
  for ch in normalized.chars().flat_map(char::to_lowercase) {
    if ch.is_whitespace() || ch == '-' {
      dash = true;
    } else if ch == '_' || {
      let category = categories.get(ch);
      GeneralCategoryGroup::Letter.contains(category) || GeneralCategoryGroup::Number.contains(category)
    } {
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

/// The ids of one document's headings, handed out in order. Every id given out
/// or reserved is taken: a later heading never gets it again, including one
/// whose own text already ends in a suffix (`A`, `A`, `A-2` give `heading-a`,
/// `heading-a-2`, `heading-a-2-2`).
#[derive(Debug, Default)]
pub struct Anchors {
  used: HashSet<String>,
  next_suffix: HashMap<String, usize>,
}

impl Anchors {
  /// The id of the next heading, whose plain text is `text`.
  pub fn next(&mut self, text: &str) -> String {
    self.claim(base_id(text))
  }

  /// `base` when it is free, otherwise the first free `base-N`.
  pub fn claim(&mut self, base: String) -> String {
    if self.used.insert(base.clone()) {
      return base;
    }
    let suffix = self.next_suffix.entry(base.clone()).or_insert(2);
    loop {
      let candidate = format!("{base}-{suffix}");
      *suffix += 1;
      if self.used.insert(candidate.clone()) {
        return candidate;
      }
    }
  }

  /// Marks `id` as taken without handing it out.
  pub fn reserve(&mut self, id: &str) {
    self.used.insert(id.to_string());
  }
}

#[cfg(test)]
mod tests {
  use super::*;

  #[test]
  fn base_ids() {
    assert_eq!(base_id("Hello, World!"), "heading-hello-world");
    assert_eq!(base_id("  多 个   空格 "), "heading-多-个-空格");
    assert_eq!(base_id("a -- b"), "heading-a-b");
    assert_eq!(base_id("snake_case"), "heading-snake_case");
    assert_eq!(base_id("!!!"), "heading-heading");
    assert_eq!(base_id(""), "heading-heading");
  }

  #[test]
  fn compatibility_characters_and_marks() {
    assert_eq!(base_id("Ｆｕｌｌ Ｗｉｄｔｈ"), "heading-full-width");
    assert_eq!(base_id("Ⅳ 章"), "heading-iv-章");
    assert_eq!(base_id("x² 上标"), "heading-x2-上标");
    assert_eq!(base_id("ﬁle ①"), "heading-file-1");
    assert_eq!(base_id("हिन्दी भाषा"), "heading-हनद-भष");
    assert_eq!(base_id("Cafe\u{301} Café"), "heading-café-café");
  }

  #[test]
  fn repeats_never_collide() {
    let mut anchors = Anchors::default();
    let ids: Vec<String> = ["A", "A", "A-2", "A", "a 2"].iter().map(|t| anchors.next(t)).collect();
    assert_eq!(ids, ["heading-a", "heading-a-2", "heading-a-2-2", "heading-a-3", "heading-a-2-3"]);
    let mut anchors = Anchors::default();
    let ids: Vec<String> = ["A-2", "A", "A"].iter().map(|t| anchors.next(t)).collect();
    assert_eq!(ids, ["heading-a-2", "heading-a", "heading-a-3"]);
    let unique: HashSet<&String> = ids.iter().collect();
    assert_eq!(unique.len(), ids.len());
  }
}
