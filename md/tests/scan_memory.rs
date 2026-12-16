//! The folder index scans every note in the open folder in the background, so
//! scanning a long note must not cost many times the note's own size (the
//! parser's whole event list, kept until the scan ended, made it about 30
//! times; streamed, it is about 11).
//! One test in its own binary, so the counting allocator sees no other test's
//! work.

use std::alloc::{GlobalAlloc, Layout, System};
use std::sync::atomic::{AtomicUsize, Ordering};

struct Counting;

static CURRENT: AtomicUsize = AtomicUsize::new(0);
static PEAK: AtomicUsize = AtomicUsize::new(0);

unsafe impl GlobalAlloc for Counting {
  unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
    let pointer = unsafe { System.alloc(layout) };
    if !pointer.is_null() {
      let now = CURRENT.fetch_add(layout.size(), Ordering::SeqCst) + layout.size();
      PEAK.fetch_max(now, Ordering::SeqCst);
    }
    pointer
  }

  unsafe fn dealloc(&self, pointer: *mut u8, layout: Layout) {
    unsafe { System.dealloc(pointer, layout) };
    CURRENT.fetch_sub(layout.size(), Ordering::SeqCst);
  }
}

#[global_allocator]
static ALLOCATOR: Counting = Counting;

/// Bytes allocated at most while `work` runs, beyond what was live before.
fn peak_during<T>(work: impl FnOnce() -> T) -> (T, usize) {
  let before = CURRENT.load(Ordering::SeqCst);
  PEAK.store(before, Ordering::SeqCst);
  let result = work();
  (result, PEAK.load(Ordering::SeqCst) - before)
}

/// The memory budget's documents (tools/memory/gen_docs.py): headings, lists,
/// a table, code and a quote per section, here with a wiki link in each.
fn document(sections: usize) -> String {
  let chinese =
    "这是一段中文正文，用来测试排版和输入法相关的内存占用。Vellora 是一个 Markdown 阅读与编辑器。";
  let mut text = String::from("# 测试文档\n\n");
  for n in 0..sections {
    text += &format!("## 第 {n} 节 Section {n}\n\n{}\n\n", chinese.repeat(3));
    text += &format!(
      "Lorem ipsum **bold**, *italic*, `code`, [link](https://example.com), see [[note {n}#part|it]].\n\n"
    );
    text += "- 项目一\n- 项目二\n  - 子项\n- [x] 任务完成\n- [ ] 任务未完成\n\n";
    text += "| 列 A | 列 B | 列 C |\n|---|---|---|\n";
    for i in 0..5 {
      text += &format!("| {i} | 值{i} | {} |\n", i * i);
    }
    text += "\n```rust\nfn main() {\n    println!(\"hello {}\", 42);\n}\n```\n\n> 引用：内存测试。\n\n";
  }
  text
}

#[test]
fn scanning_a_long_note_keeps_a_small_working_set() {
  let source = document(2000);
  let size = source.len();
  let ((links, headings), peak) = peak_during(|| vellora_md::wikilink::scan(&source));
  assert_eq!(links.len(), 2000);
  assert_eq!(headings.len(), 2001);
  assert_eq!(headings[1], "第 0 节 Section 0");
  eprintln!("scan: {size} bytes of Markdown, at most {peak} bytes allocated");
  assert!(peak < 16 * size, "scan allocated {peak} bytes for {size} bytes of Markdown");

  // The folder index asks for links only: a note without `[[` is not parsed.
  let plain = source.replace("[[", "(");
  let (links, peak) = peak_during(|| vellora_md::wikilink::scan_links(&plain));
  assert!(links.is_empty());
  eprintln!("scan_links without links: at most {peak} bytes allocated");
  assert!(peak < 64 * 1024, "{peak}");
  let (links, _) = peak_during(|| vellora_md::wikilink::scan_links(&source));
  assert_eq!(links.len(), 2000);
  let (headings, headings_peak) = peak_during(|| vellora_md::wikilink::scan_headings(&source));
  assert_eq!(headings.len(), 2001);
  assert_eq!(headings[1], "第 0 节 Section 0");
  assert!(headings_peak < 16 * size, "scan_headings allocated {headings_peak} bytes");
}
