//! Native inline `data:image` decoding and image extraction bridge.
//!
//! Security and memory invariants:
//! - Inline `data:image/...;base64,...` images are restricted to the same 5
//!   raster formats (`png`, `jpeg`, `gif`, `webp`, `bmp`) and 10 MiB decoded
//!   cap, with binary magic + dimension validation (<= 100M pixels, <= 32768
//!   per side). SVG and non-base64 data URIs are rejected.
//! - Scanning streams base64 without holding full image payloads or embedding
//!   data URIs in scan JSON.
//! - Execution processes one image at a time and drops each byte buffer before
//!   moving to the next, keeping peak memory bounded.
//! - Extracted files are strictly confined to the document's directory tree and
//!   created atomically with `create_new(true)` so existing files are never
//!   overwritten; newly written files and newly created empty directories are
//!   rolled back if rewriting fails or makes no change.

use std::collections::{HashMap, HashSet};
use std::ffi::c_char;
use std::fs::{self, OpenOptions};
use std::io::Write;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::{Component, Path, PathBuf};

use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use vellora_core::i18n::text;
use vellora_core::image_access::DEFAULT_MAX_MARKDOWN_IMAGE_BYTES;
use vellora_core::path_policy::{is_path_inside_directory, normalize_path, resolve_document_relative_path};
use vellora_core::rename::{is_bidi_control, is_reserved_windows_name};
use vellora_md::image_transfer::{self as md_img, ImageOccurrence, ImageSyntax, ScanResult};

use crate::{error_json, from_c, from_c_len, guarded, str_to_c};

/// Single-image raw binary cap (10 MiB), matching `vellora_core::image_access`.
pub const MAX_SINGLE_IMAGE_BYTES: u64 = DEFAULT_MAX_MARKDOWN_IMAGE_BYTES;
/// Maximum UTF-8 byte length of the resulting Markdown after embedding images.
pub const MAX_OUTPUT_UTF8_BYTES: usize = 64 * 1024 * 1024;
/// Maximum decoded pixels and per-side dimension (matching DocumentView).
const MAX_IMAGE_PIXELS: u64 = 100_000_000;
const MAX_IMAGE_DIMENSION: u32 = 32_768;
/// Header probe size for lightweight scan validation without full-file reads.
const HEADER_PROBE_BYTES: usize = 64 * 1024;
/// Maximum collision-avoidance suffixes when extracting to a directory.
const MAX_UNIQUE_FILENAME_ATTEMPTS: usize = 10_000;

// ---------------------------------------------------------------------------
// Raster image magic & dimension inspection
// ---------------------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum RasterFormat {
  Png,
  Jpeg,
  Gif,
  Webp,
  Bmp,
}

impl RasterFormat {
  pub(crate) fn mime(self) -> &'static str {
    match self {
      Self::Png => "image/png",
      Self::Jpeg => "image/jpeg",
      Self::Gif => "image/gif",
      Self::Webp => "image/webp",
      Self::Bmp => "image/bmp",
    }
  }

  pub(crate) fn extension(self) -> &'static str {
    match self {
      Self::Png => "png",
      Self::Jpeg => "jpg",
      Self::Gif => "gif",
      Self::Webp => "webp",
      Self::Bmp => "bmp",
    }
  }

  fn from_mime(mime: &str) -> Option<Self> {
    match mime.trim().to_ascii_lowercase().as_str() {
      "image/png" => Some(Self::Png),
      "image/jpeg" | "image/jpg" | "image/pjpeg" => Some(Self::Jpeg),
      "image/gif" => Some(Self::Gif),
      "image/webp" => Some(Self::Webp),
      "image/bmp" | "image/x-ms-bmp" => Some(Self::Bmp),
      _ => None,
    }
  }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct ImageHeaderInfo {
  format: RasterFormat,
  width: u32,
  height: u32,
}

fn valid_dimensions(width: u32, height: u32) -> bool {
  width > 0
    && height > 0
    && width <= MAX_IMAGE_DIMENSION
    && height <= MAX_IMAGE_DIMENSION
    && (u64::from(width) * u64::from(height)) <= MAX_IMAGE_PIXELS
}

fn inspect_image_header(bytes: &[u8], full_file: bool) -> Result<ImageHeaderInfo, (&'static str, String)> {
  if bytes.len() < 10 {
    return Err((
      "INVALID_IMAGE",
      text("图片数据无效或已损坏。", "The image data is invalid or corrupted.").to_string(),
    ));
  }

  // PNG: 8-byte signature + IHDR chunk (length 13 + "IHDR" + width + height)
  if bytes.starts_with(b"\x89PNG\r\n\x1a\n") {
    if bytes.len() < 24 || &bytes[8..16] != b"\x00\x00\x00\x0dIHDR" {
      return Err(("INVALID_IMAGE", text("PNG 图片头损坏。", "Corrupted PNG image header.").to_string()));
    }
    let w = u32::from_be_bytes([bytes[16], bytes[17], bytes[18], bytes[19]]);
    let h = u32::from_be_bytes([bytes[20], bytes[21], bytes[22], bytes[23]]);
    if !valid_dimensions(w, h) {
      return Err((
        "IMAGE_DIMENSIONS_INVALID",
        text("图片尺寸无效或超出安全上限。", "Image dimensions are invalid or exceed the safety limit.")
          .to_string(),
      ));
    }
    return Ok(ImageHeaderInfo { format: RasterFormat::Png, width: w, height: h });
  }

  // GIF: GIF87a / GIF89a + 2-byte LE width + 2-byte LE height
  if bytes.starts_with(b"GIF87a") || bytes.starts_with(b"GIF89a") {
    let w = u32::from(u16::from_le_bytes([bytes[6], bytes[7]]));
    let h = u32::from(u16::from_le_bytes([bytes[8], bytes[9]]));
    if !valid_dimensions(w, h) {
      return Err((
        "IMAGE_DIMENSIONS_INVALID",
        text("GIF 图片尺寸无效或超出安全上限。", "GIF dimensions are invalid or exceed the safety limit.")
          .to_string(),
      ));
    }
    return Ok(ImageHeaderInfo { format: RasterFormat::Gif, width: w, height: h });
  }

  // WebP: RIFF <size> WEBP + VP8 / VP8L / VP8X
  if bytes.len() >= 20 && bytes.starts_with(b"RIFF") && &bytes[8..12] == b"WEBP" {
    let declared = u64::from(u32::from_le_bytes([bytes[4], bytes[5], bytes[6], bytes[7]])) + 8;
    if declared < 20 || (full_file && declared > bytes.len() as u64) {
      return Err((
        "INVALID_IMAGE",
        text("WebP 图片数据不完整或已损坏。", "Incomplete or corrupted WebP image.").to_string(),
      ));
    }
    let chunk = &bytes[12..16];
    let dims = if chunk == b"VP8 " && bytes.len() >= 30 && &bytes[23..26] == b"\x9d\x01\x2a" {
      let w = u32::from(u16::from_le_bytes([bytes[26], bytes[27]]) & 0x3FFF);
      let h = u32::from(u16::from_le_bytes([bytes[28], bytes[29]]) & 0x3FFF);
      Some((w, h))
    } else if chunk == b"VP8L" && bytes.len() >= 25 && bytes[20] == 0x2F {
      let bits = u32::from_le_bytes([bytes[21], bytes[22], bytes[23], bytes[24]]);
      let w = (bits & 0x3FFF) + 1;
      let h = ((bits >> 14) & 0x3FFF) + 1;
      Some((w, h))
    } else if chunk == b"VP8X" && bytes.len() >= 30 {
      let w = 1 + (u32::from(bytes[24]) | (u32::from(bytes[25]) << 8) | (u32::from(bytes[26]) << 16));
      let h = 1 + (u32::from(bytes[27]) | (u32::from(bytes[28]) << 8) | (u32::from(bytes[29]) << 16));
      Some((w, h))
    } else {
      None
    };
    let Some((w, h)) = dims else {
      return Err(("INVALID_IMAGE", text("WebP 图片头无效。", "Invalid WebP image header.").to_string()));
    };
    if !valid_dimensions(w, h) {
      return Err((
        "IMAGE_DIMENSIONS_INVALID",
        text("WebP 图片尺寸无效或超出安全上限。", "WebP dimensions are invalid or exceed the safety limit.")
          .to_string(),
      ));
    }
    return Ok(ImageHeaderInfo { format: RasterFormat::Webp, width: w, height: h });
  }

  // BMP: "BM" + 12-byte header + DIB header (>= 12 bytes)
  if bytes.len() >= 26 && bytes.starts_with(b"BM") {
    let dib_size = u32::from_le_bytes([bytes[14], bytes[15], bytes[16], bytes[17]]);
    let dims = if dib_size == 12 {
      let w = u32::from(u16::from_le_bytes([bytes[18], bytes[19]]));
      let h = u32::from(u16::from_le_bytes([bytes[20], bytes[21]]));
      Some((w, h))
    } else if dib_size >= 40 && bytes.len() >= 26 {
      let w = i32::from_le_bytes([bytes[18], bytes[19], bytes[20], bytes[21]]);
      let h = i32::from_le_bytes([bytes[22], bytes[23], bytes[24], bytes[25]]);
      if w > 0 && h != 0 && h != i32::MIN {
        Some((w as u32, h.unsigned_abs()))
      } else {
        None
      }
    } else {
      None
    };
    let Some((w, h)) = dims else {
      return Err(("INVALID_IMAGE", text("BMP 图片头无效。", "Invalid BMP image header.").to_string()));
    };
    if !valid_dimensions(w, h) {
      return Err((
        "IMAGE_DIMENSIONS_INVALID",
        text("BMP 图片尺寸无效或超出安全上限。", "BMP dimensions are invalid or exceed the safety limit.")
          .to_string(),
      ));
    }
    return Ok(ImageHeaderInfo { format: RasterFormat::Bmp, width: w, height: h });
  }

  // JPEG: SOI (FF D8) followed by marker segments until SOF
  if bytes.len() >= 4 && bytes[0] == 0xFF && bytes[1] == 0xD8 && bytes[2] == 0xFF {
    let mut i = 2usize;
    while i < bytes.len() {
      if bytes[i] != 0xFF {
        return Err((
          "INVALID_IMAGE",
          text("JPEG 图片结构损坏。", "Corrupted JPEG image structure.").to_string(),
        ));
      }
      while i < bytes.len() && bytes[i] == 0xFF {
        i += 1;
      }
      if i >= bytes.len() {
        break;
      }
      let marker = bytes[i];
      i += 1;
      // Standalone markers without length
      if marker == 0x00 || marker == 0x01 || (0xD0..=0xD8).contains(&marker) {
        continue;
      }
      // EOI or SOS before SOF
      if marker == 0xD9 || marker == 0xDA {
        break;
      }
      if i + 2 > bytes.len() {
        if !full_file {
          return Ok(ImageHeaderInfo { format: RasterFormat::Jpeg, width: 0, height: 0 });
        }
        return Err(("INVALID_IMAGE", text("JPEG 图片数据截断。", "Truncated JPEG image data.").to_string()));
      }
      let seg_len = usize::from(u16::from_be_bytes([bytes[i], bytes[i + 1]]));
      if seg_len < 2 {
        return Err(("INVALID_IMAGE", text("JPEG 段长度无效。", "Invalid JPEG segment length.").to_string()));
      }
      let is_sof = matches!(
        marker,
        0xC0 | 0xC1 | 0xC2 | 0xC3 | 0xC5 | 0xC6 | 0xC7 | 0xC9 | 0xCA | 0xCB | 0xCD | 0xCE | 0xCF
      );
      if is_sof {
        if i + 7 > bytes.len() {
          if !full_file {
            return Ok(ImageHeaderInfo { format: RasterFormat::Jpeg, width: 0, height: 0 });
          }
          return Err(("INVALID_IMAGE", text("JPEG 帧头截断。", "Truncated JPEG frame header.").to_string()));
        }
        let h = u32::from(u16::from_be_bytes([bytes[i + 3], bytes[i + 4]]));
        let w = u32::from(u16::from_be_bytes([bytes[i + 5], bytes[i + 6]]));
        if !valid_dimensions(w, h) {
          return Err((
            "IMAGE_DIMENSIONS_INVALID",
            text(
              "JPEG 图片尺寸无效或超出安全上限。",
              "JPEG dimensions are invalid or exceed the safety limit.",
            )
            .to_string(),
          ));
        }
        return Ok(ImageHeaderInfo { format: RasterFormat::Jpeg, width: w, height: h });
      }
      if i + seg_len > bytes.len() {
        if !full_file {
          return Ok(ImageHeaderInfo { format: RasterFormat::Jpeg, width: 0, height: 0 });
        }
        return Err(("INVALID_IMAGE", text("JPEG 图片数据截断。", "Truncated JPEG image data.").to_string()));
      }
      i += seg_len;
    }
    if !full_file {
      return Ok(ImageHeaderInfo { format: RasterFormat::Jpeg, width: 0, height: 0 });
    }
    return Err((
      "INVALID_IMAGE",
      text("JPEG 图片缺少有效帧信息。", "JPEG image is missing frame dimensions.").to_string(),
    ));
  }

  Err((
    "INVALID_IMAGE",
    text("文件内容不是有效的受支持图片格式。", "File contents are not a valid supported image.").to_string(),
  ))
}

// ---------------------------------------------------------------------------
// Base64 streaming decode & direct encode + data:image URI handling
// ---------------------------------------------------------------------------

#[inline]
fn b64_val(b: u8) -> Option<u8> {
  match b {
    b'A'..=b'Z' => Some(b - b'A'),
    b'a'..=b'z' => Some(b - b'a' + 26),
    b'0'..=b'9' => Some(b - b'0' + 52),
    b'+' => Some(62),
    b'/' => Some(63),
    _ => None,
  }
}

pub(crate) fn is_data_uri(src: &str) -> bool {
  md_img::is_data_uri(src)
}

struct ParsedDataHeader<'a> {
  declared_format: RasterFormat,
  payload: &'a str,
}

fn parse_data_image_header(raw: &str) -> Result<ParsedDataHeader<'_>, (&'static str, String)> {
  let trimmed = raw.trim();
  let Some(after_scheme) =
    trimmed.get(..5).filter(|p| p.eq_ignore_ascii_case("data:")).map(|_| &trimmed[5..])
  else {
    return Err((
      "UNSUPPORTED_IMAGE_SOURCE",
      text("不是有效的内嵌图片。", "Not a valid embedded image.").to_string(),
    ));
  };
  let Some((meta, payload)) = after_scheme.split_once(',') else {
    return Err((
      "INVALID_IMAGE",
      text("内嵌图片缺少数据段。", "Embedded image is missing payload data.").to_string(),
    ));
  };
  let mut parts = meta.split(';');
  let mime_part = parts.next().unwrap_or("").trim();
  let mut is_base64 = false;
  for param in parts {
    if param.trim().eq_ignore_ascii_case("base64") {
      is_base64 = true;
    }
  }
  if !is_base64 {
    return Err((
      "UNSUPPORTED_DATA_ENCODING",
      text("仅支持 Base64 编码的内嵌图片。", "Only Base64-encoded embedded images are supported.")
        .to_string(),
    ));
  }
  let Some(format) = RasterFormat::from_mime(mime_part) else {
    return Err((
      "UNSUPPORTED_IMAGE_TYPE",
      text(
        "不支持该内嵌图片类型（仅支持 PNG/JPEG/GIF/WebP/BMP）。",
        "Unsupported embedded image type (PNG/JPEG/GIF/WebP/BMP only).",
      )
      .to_string(),
    ));
  };
  Ok(ParsedDataHeader { declared_format: format, payload })
}

struct DecodedBase64 {
  size: usize,
  sha256_hex: String,
  header_info: ImageHeaderInfo,
  bytes: Option<Vec<u8>>,
}

fn decode_data_image_impl(
  raw: &str,
  collect_bytes: bool,
  max_bytes: usize,
) -> Result<DecodedBase64, (&'static str, String)> {
  let header = parse_data_image_header(raw)?;
  let payload = header.payload.as_bytes();

  // Quick upper bound reject before allocating output buffer when collecting.
  let approx_non_ws = payload.len();
  let initial_cap = if collect_bytes { ((approx_non_ws / 4) * 3).min(max_bytes) } else { 0 };
  let mut collected: Option<Vec<u8>> = collect_bytes.then(|| Vec::with_capacity(initial_cap));
  let mut header_probe: Vec<u8> =
    if collect_bytes { Vec::new() } else { Vec::with_capacity(HEADER_PROBE_BYTES.min(max_bytes).min(4096)) };

  let mut hasher = Sha256::new();
  let mut total_decoded = 0usize;
  let mut quad = [0u8; 4];
  let mut qlen = 0usize;
  let mut seen_padding = false;

  let mut emit_bytes = |chunk: &[u8]| -> Result<(), (&'static str, String)> {
    total_decoded = total_decoded.saturating_add(chunk.len());
    if total_decoded > max_bytes {
      return Err((
        "IMAGE_TOO_LARGE",
        text("图片超过 10 MB 上限，已跳过。", "Image exceeds the 10 MB limit; skipped.").to_string(),
      ));
    }
    hasher.update(chunk);
    if let Some(buf) = collected.as_mut() {
      buf.extend_from_slice(chunk);
    } else if header_probe.len() < HEADER_PROBE_BYTES {
      let take = (HEADER_PROBE_BYTES - header_probe.len()).min(chunk.len());
      header_probe.extend_from_slice(&chunk[..take]);
    }
    Ok(())
  };

  for &b in payload {
    if matches!(b, b' ' | b'\t' | b'\r' | b'\n') {
      continue;
    }
    if seen_padding {
      return Err((
        "INVALID_IMAGE",
        text("内嵌图片的 Base64 编码损坏。", "Corrupted Base64 payload in embedded image.").to_string(),
      ));
    }
    quad[qlen] = b;
    qlen += 1;
    if qlen == 4 {
      qlen = 0;
      let pad = if quad[3] == b'=' {
        if quad[2] == b'=' {
          2
        } else {
          1
        }
      } else {
        0
      };
      if pad > 0 {
        seen_padding = true;
      }
      let (Some(a), Some(b_val)) = (b64_val(quad[0]), b64_val(quad[1])) else {
        return Err((
          "INVALID_IMAGE",
          text("内嵌图片的 Base64 编码损坏。", "Corrupted Base64 payload in embedded image.").to_string(),
        ));
      };
      if pad == 2 {
        let out = [(a << 2) | (b_val >> 4)];
        emit_bytes(&out)?;
      } else if pad == 1 {
        let Some(c) = b64_val(quad[2]) else {
          return Err((
            "INVALID_IMAGE",
            text("内嵌图片的 Base64 编码损坏。", "Corrupted Base64 payload in embedded image.").to_string(),
          ));
        };
        let out = [(a << 2) | (b_val >> 4), (b_val << 4) | (c >> 2)];
        emit_bytes(&out)?;
      } else {
        let (Some(c), Some(d)) = (b64_val(quad[2]), b64_val(quad[3])) else {
          return Err((
            "INVALID_IMAGE",
            text("内嵌图片的 Base64 编码损坏。", "Corrupted Base64 payload in embedded image.").to_string(),
          ));
        };
        let out = [(a << 2) | (b_val >> 4), (b_val << 4) | (c >> 2), (c << 6) | d];
        emit_bytes(&out)?;
      }
    }
  }

  // Allow valid unpadded trailing 2 or 3 base64 characters, reject 1 dangling char.
  if qlen == 1 {
    return Err((
      "INVALID_IMAGE",
      text("内嵌图片的 Base64 编码长度无效。", "Invalid Base64 length in embedded image.").to_string(),
    ));
  } else if qlen == 2 {
    let (Some(a), Some(b_val)) = (b64_val(quad[0]), b64_val(quad[1])) else {
      return Err((
        "INVALID_IMAGE",
        text("内嵌图片的 Base64 编码损坏。", "Corrupted Base64 payload in embedded image.").to_string(),
      ));
    };
    emit_bytes(&[(a << 2) | (b_val >> 4)])?;
  } else if qlen == 3 {
    let (Some(a), Some(b_val), Some(c)) = (b64_val(quad[0]), b64_val(quad[1]), b64_val(quad[2])) else {
      return Err((
        "INVALID_IMAGE",
        text("内嵌图片的 Base64 编码损坏。", "Corrupted Base64 payload in embedded image.").to_string(),
      ));
    };
    emit_bytes(&[(a << 2) | (b_val >> 4), (b_val << 4) | (c >> 2)])?;
  }

  if total_decoded == 0 {
    return Err((
      "INVALID_IMAGE",
      text("内嵌图片内容为空。", "Embedded image payload is empty.").to_string(),
    ));
  }

  let (probe_slice, full_file) = match collected.as_deref() {
    Some(full) => (full, true),
    None => (header_probe.as_slice(), total_decoded <= header_probe.len()),
  };
  let header_info = inspect_image_header(probe_slice, full_file)?;
  // Reject wildly mismatched masquerading headers if desired, while allowing
  // benign raster mismatches (e.g. jpg labeled png) using detected magic format.
  let _ = header.declared_format;

  Ok(DecodedBase64 {
    size: total_decoded,
    sha256_hex: format!("{:x}", hasher.finalize()),
    header_info,
    bytes: collected,
  })
}

#[derive(Debug)]
pub(crate) struct InspectedDataImage {
  pub path_id: String,
  pub modified_at: String,
  pub mime: &'static str,
  pub size: usize,
}

#[derive(Debug)]
pub(crate) struct DecodedDataImage {
  pub modified_at: String,
  pub mime: &'static str,
  pub bytes: Vec<u8>,
}

/// Validates a `data:image/...;base64,...` URI without retaining full decoded
/// payload bytes, for `vellora_image` and `vellora_image_stat`.
pub(crate) fn inspect_data_image(src: &str) -> Result<InspectedDataImage, Value> {
  let decoded = decode_data_image_impl(src, false, MAX_SINGLE_IMAGE_BYTES as usize)
    .map_err(|(code, msg)| error_json(code, &msg))?;
  let path_id = format!("data-image:{}", decoded.sha256_hex);
  let modified_at = format!("inline:{}", decoded.sha256_hex);
  Ok(InspectedDataImage { path_id, modified_at, mime: decoded.header_info.format.mime(), size: decoded.size })
}

/// Validates and decodes a `data:image/...;base64,...` URI for `vellora_image_read`.
pub(crate) fn decode_data_image(src: &str) -> Result<DecodedDataImage, Value> {
  let decoded = decode_data_image_impl(src, true, MAX_SINGLE_IMAGE_BYTES as usize)
    .map_err(|(code, msg)| error_json(code, &msg))?;
  let modified_at = format!("inline:{}", decoded.sha256_hex);
  Ok(DecodedDataImage {
    modified_at,
    mime: decoded.header_info.format.mime(),
    bytes: decoded.bytes.unwrap_or_default(),
  })
}

// ---------------------------------------------------------------------------
// Filename sanitization & safe non-overwriting extraction helpers
// ---------------------------------------------------------------------------

fn sanitize_filename_stem(raw: &str, fallback_index: usize) -> String {
  let mut cleaned = String::new();
  let mut last_dash = false;
  for ch in raw.trim().chars() {
    if ch.is_control()
      || is_bidi_control(ch)
      || matches!(ch, '/' | '\\' | ':' | '*' | '?' | '"' | '<' | '>' | '|' | '#' | '%')
    {
      if !cleaned.is_empty() && !last_dash {
        cleaned.push('-');
        last_dash = true;
      }
      continue;
    }
    if ch.is_whitespace() {
      if !cleaned.is_empty() && !last_dash {
        cleaned.push('-');
        last_dash = true;
      }
      continue;
    }
    cleaned.push(ch);
    last_dash = false;
    if cleaned.chars().count() >= 48 {
      break;
    }
  }
  let trimmed = cleaned.trim_matches(|c: char| c == '.' || c == '-' || c == ' ');
  if trimmed.is_empty() || is_reserved_windows_name(trimmed) {
    format!("image-{}", fallback_index + 1)
  } else {
    trimmed.to_string()
  }
}

fn extract_stem(occ: &ImageOccurrence, index: usize) -> String {
  let seed = if occ.alt.trim().is_empty() { occ.ref_key.as_deref().unwrap_or_default() } else { &occ.alt };
  sanitize_filename_stem(seed, index)
}

fn is_drive_relative(raw: &str) -> bool {
  let bytes = raw.as_bytes();
  bytes.len() >= 2
    && bytes[0].is_ascii_alphabetic()
    && bytes[1] == b':'
    && !bytes.get(2).is_some_and(|&b| b == b'/' || b == b'\\')
}

#[derive(Debug)]
struct ExtractDirPlan {
  canonical_doc_dir: PathBuf,
  target_path: PathBuf,
  pending_segments: Vec<String>,
}

/// Validates that `target_dir` resides inside `document_path`'s directory tree
/// without creating any directory on disk yet.
fn plan_extract_directory(document_path: &str, target_dir: &str) -> Result<ExtractDirPlan, Value> {
  if document_path.trim().is_empty() {
    return Err(error_json(
      "UNSAVED_DOCUMENT",
      text(
        "请先保存当前 Markdown 文档，再提取图片。",
        "Save the current Markdown document before extracting images.",
      ),
    ));
  }
  let trimmed_target = target_dir.trim();
  if trimmed_target.is_empty() {
    return Err(error_json(
      "INVALID_TARGET_DIR",
      text("请选择有效的图片提取文件夹。", "Choose a valid target folder for extracted images."),
    ));
  }
  if is_drive_relative(trimmed_target) {
    return Err(error_json(
      "TARGET_OUTSIDE_DOCUMENT",
      text(
        "提取文件夹必须位于当前文档所在目录内。",
        "The extraction folder must be inside the document's directory.",
      ),
    ));
  }

  let doc_path = Path::new(document_path);
  if !doc_path.is_absolute() {
    return Err(error_json(
      "INVALID_ARGUMENT",
      text("文档路径必须是绝对路径。", "Document path must be an absolute path."),
    ));
  }
  let Some(doc_parent) = doc_path.parent().filter(|p| !p.as_os_str().is_empty()) else {
    return Err(error_json("INVALID_ARGUMENT", text("文档路径无效。", "Invalid document path.")));
  };
  let canonical_doc_dir = fs::canonicalize(doc_parent).map_err(|_| {
    error_json(
      "DOCUMENT_DIR_NOT_FOUND",
      text("无法访问当前文档所在目录。", "Cannot access the document's directory."),
    )
  })?;
  if !canonical_doc_dir.is_dir() {
    return Err(error_json(
      "DOCUMENT_DIR_NOT_FOUND",
      text("当前文档所在目录无效。", "The document's directory is invalid."),
    ));
  }

  let candidate = Path::new(trimmed_target);
  let joined =
    if candidate.is_absolute() { candidate.to_path_buf() } else { canonical_doc_dir.join(candidate) };
  let normalized_target = normalize_path(&joined);

  // Check lexical containment against both raw and canonical document dirs.
  if !is_path_inside_directory(&normalized_target, &canonical_doc_dir)
    && !is_path_inside_directory(&normalized_target, doc_parent)
  {
    return Err(error_json(
      "TARGET_OUTSIDE_DOCUMENT",
      text(
        "提取文件夹必须位于当前 Markdown 文件所在目录内，否则文档无法加载这些相对路径图片。",
        "The extraction folder must be inside the current Markdown file's directory so the document can load the relative images.",
      ),
    ));
  }

  // Walk upward to the deepest existing ancestor and verify canonical containment
  // so an intermediate symlink cannot escape outside the document directory.
  let mut cursor = normalized_target.clone();
  let mut missing_segments: Vec<String> = Vec::new();
  loop {
    match fs::symlink_metadata(&cursor) {
      Ok(meta) => {
        if !meta.is_dir() && !meta.file_type().is_symlink() {
          return Err(error_json(
            "TARGET_NOT_A_DIRECTORY",
            text(
              "提取目标路径已存在且不是文件夹。",
              "The target extraction path already exists and is not a folder.",
            ),
          ));
        }
        let canonical_ancestor = fs::canonicalize(&cursor).map_err(|_| {
          error_json(
            "TARGET_OUTSIDE_DOCUMENT",
            text("无法验证提取文件夹路径。", "Cannot verify the extraction folder path."),
          )
        })?;
        if !canonical_ancestor.is_dir() {
          return Err(error_json(
            "TARGET_NOT_A_DIRECTORY",
            text("提取目标路径不是文件夹。", "The target extraction path is not a folder."),
          ));
        }
        if !is_path_inside_directory(&canonical_ancestor, &canonical_doc_dir) {
          return Err(error_json(
            "TARGET_OUTSIDE_DOCUMENT",
            text(
              "提取文件夹（含符号链接目标）超出了当前文档目录边界。",
              "The extraction folder (including symlink targets) escapes the current document directory.",
            ),
          ));
        }
        missing_segments.reverse();
        return Ok(ExtractDirPlan {
          canonical_doc_dir,
          target_path: canonical_ancestor,
          pending_segments: missing_segments,
        });
      }
      Err(_) => {
        let Some(name) = cursor.file_name().and_then(|n| n.to_str()) else {
          return Err(error_json(
            "TARGET_OUTSIDE_DOCUMENT",
            text("无法解析提取文件夹路径。", "Cannot resolve the extraction folder path."),
          ));
        };
        if name.is_empty()
          || name == "."
          || name == ".."
          || name.contains(['/', '\\', '\0'])
          || name.chars().any(|c| c.is_control() || is_bidi_control(c))
          || is_reserved_windows_name(name)
        {
          return Err(error_json(
            "INVALID_TARGET_DIR",
            text("提取文件夹名称包含无效字符。", "The extraction folder name contains invalid characters."),
          ));
        }
        missing_segments.push(name.to_string());
        let Some(parent) = cursor.parent() else {
          return Err(error_json(
            "TARGET_OUTSIDE_DOCUMENT",
            text(
              "提取文件夹必须位于当前文档目录内。",
              "The extraction folder must be inside the document directory.",
            ),
          ));
        };
        cursor = parent.to_path_buf();
      }
    }
  }
}

fn rollback_extracted(written_paths: &[PathBuf], created_dirs: &[PathBuf]) {
  for path in written_paths {
    let _ = fs::remove_file(path);
  }
  for dir in created_dirs.iter().rev() {
    let _ = fs::remove_dir(dir);
  }
}

fn materialize_extract_directory(plan: &ExtractDirPlan) -> Result<(PathBuf, Vec<PathBuf>), Value> {
  let mut current = plan.target_path.clone();
  let mut created_dirs: Vec<PathBuf> = Vec::new();
  for seg in &plan.pending_segments {
    current.push(seg);
    match fs::create_dir(&current) {
      Ok(()) => {
        created_dirs.push(current.clone());
      }
      Err(err) if err.kind() == std::io::ErrorKind::AlreadyExists => {
        let meta = fs::symlink_metadata(&current).map_err(|_| {
          rollback_extracted(&[], &created_dirs);
          error_json("DIR_CREATE_FAILED", text("无法访问提取文件夹。", "Cannot access extraction folder."))
        })?;
        if meta.file_type().is_symlink() || !meta.is_dir() {
          rollback_extracted(&[], &created_dirs);
          return Err(error_json(
            "TARGET_OUTSIDE_DOCUMENT",
            text("提取路径存在非目录项或符号链接。", "Extraction path contains a non-directory or symlink."),
          ));
        }
      }
      Err(_) => {
        rollback_extracted(&[], &created_dirs);
        return Err(error_json(
          "DIR_CREATE_FAILED",
          text(
            "无法创建图片提取文件夹，请检查权限。",
            "Cannot create the extraction folder. Check permissions.",
          ),
        ));
      }
    }
  }
  let canonical_target = fs::canonicalize(&current).map_err(|_| {
    rollback_extracted(&[], &created_dirs);
    error_json(
      "DIR_CREATE_FAILED",
      text("无法验证已创建的提取文件夹。", "Cannot verify the extraction folder."),
    )
  })?;
  if !canonical_target.is_dir() || !is_path_inside_directory(&canonical_target, &plan.canonical_doc_dir) {
    rollback_extracted(&[], &created_dirs);
    return Err(error_json(
      "TARGET_OUTSIDE_DOCUMENT",
      text("提取文件夹超出了当前文档目录边界。", "Extraction folder escapes the document directory."),
    ));
  }
  Ok((canonical_target, created_dirs))
}

fn write_unique_image_file(
  canonical_target_dir: &Path,
  stem: &str,
  ext: &str,
  bytes: &[u8],
  start_attempt: usize,
) -> Result<(PathBuf, usize), (&'static str, String)> {
  for attempt in start_attempt..MAX_UNIQUE_FILENAME_ATTEMPTS {
    let filename =
      if attempt == 0 { format!("{stem}.{ext}") } else { format!("{stem}-{}.{}", attempt + 1, ext) };
    let candidate = canonical_target_dir.join(&filename);
    match OpenOptions::new().write(true).create_new(true).open(&candidate) {
      Ok(mut file) => {
        if file.write_all(bytes).and_then(|()| file.flush()).is_err() {
          drop(file);
          let _ = fs::remove_file(&candidate);
          return Err((
            "IMAGE_WRITE_FAILED",
            text("写入提取的图片文件失败。", "Failed to write extracted image file.").to_string(),
          ));
        }
        drop(file);
        let canonical_file = fs::canonicalize(&candidate).map_err(|_| {
          let _ = fs::remove_file(&candidate);
          (
            "IMAGE_WRITE_FAILED",
            text("无法验证已写入的图片路径。", "Cannot verify written image path.").to_string(),
          )
        })?;
        if !is_path_inside_directory(&canonical_file, canonical_target_dir) {
          let _ = fs::remove_file(&candidate);
          return Err((
            "TARGET_OUTSIDE_DOCUMENT",
            text("写入目标越界，已中止。", "Written target escaped boundary; aborted.").to_string(),
          ));
        }
        return Ok((canonical_file, attempt + 1));
      }
      Err(err) if err.kind() == std::io::ErrorKind::AlreadyExists => continue,
      Err(_) => {
        return Err((
          "IMAGE_WRITE_FAILED",
          text(
            "无法创建提取的图片文件，请检查写入权限。",
            "Cannot create extracted image file. Check write permissions.",
          )
          .to_string(),
        ));
      }
    }
  }
  Err((
    "FILE_COLLISION_LIMIT",
    text(
      "目标文件夹同名文件过多，无法分配新文件名。",
      "Too many conflicting filenames in the target folder.",
    )
    .to_string(),
  ))
}

fn relative_posix_path(base_dir: &Path, file_path: &Path) -> Option<String> {
  let rel = file_path.strip_prefix(base_dir).ok()?;
  let mut parts = Vec::new();
  for comp in rel.components() {
    match comp {
      Component::Normal(s) => parts.push(s.to_str()?.to_string()),
      Component::CurDir => {}
      _ => return None,
    }
  }
  (!parts.is_empty()).then(|| parts.join("/"))
}

// ---------------------------------------------------------------------------
// Scan & Execute logic
// ---------------------------------------------------------------------------

fn format_display_bytes(bytes: u64) -> String {
  if bytes < 1024 {
    format!("{bytes} B")
  } else if bytes < 1024 * 1024 {
    format!("{:.1} KB", bytes as f64 / 1024.0)
  } else {
    format!("{:.2} MB", bytes as f64 / (1024.0 * 1024.0))
  }
}

fn scan_extract_json(content: &str) -> Value {
  let scanned = md_img::scan(content);
  let mut items = Vec::with_capacity(scanned.occurrences.len());

  for (idx, occ) in scanned.occurrences.iter().enumerate() {
    if !md_img::is_data_uri(&occ.src) {
      continue;
    }
    let ref_def = occ.ref_key.as_deref().and_then(|k| scanned.definitions.get(k));
    let shared_with_link = ref_def.is_some_and(|d| d.shared_with_link);
    let current_ref_bytes = occ.target_range.len();
    let usage_bytes = occ.usage_range.len();
    let inline_frame_bytes =
      if occ.syntax == ImageSyntax::Reference { md_img::inline_expansion_frame_bytes(occ) } else { 0 };

    match decode_data_image_impl(&occ.src, false, MAX_SINGLE_IMAGE_BYTES as usize) {
      Ok(decoded) => {
        let fmt = decoded.header_info.format;
        let suggested = format!("{}.{}", extract_stem(occ, idx), fmt.extension());
        let display = format!("data:{};base64,… ({})", fmt.mime(), format_display_bytes(decoded.size as u64));
        let projected_default = md_img::encode_relative_path(&suggested).len();
        items.push(json!({
          "id": occ.id,
          "line": occ.line,
          "syntax": occ.syntax.as_str(),
          "alt": occ.alt,
          "displaySource": display,
          "refKey": occ.ref_key,
          "sharedWithLink": shared_with_link,
          "selectable": true,
          "mime": fmt.mime(),
          "extension": fmt.extension(),
          "suggestedName": suggested,
          "contentHash": &decoded.sha256_hex,
          "width": decoded.header_info.width,
          "height": decoded.header_info.height,
          "binaryBytes": decoded.size,
          "currentRefBytes": current_ref_bytes,
          "projectedRefBytes": projected_default,
          "usageBytes": usage_bytes,
          "inlineFrameBytes": inline_frame_bytes,
          "reasonCode": "",
          "reason": "",
        }));
      }
      Err((code, msg)) => {
        let prefix: String = occ.src.chars().take(36).collect();
        items.push(json!({
          "id": occ.id,
          "line": occ.line,
          "syntax": occ.syntax.as_str(),
          "alt": occ.alt,
          "displaySource": format!("{prefix}…"),
          "refKey": occ.ref_key,
          "sharedWithLink": shared_with_link,
          "selectable": false,
          "mime": "",
          "extension": "",
          "suggestedName": "",
          "contentHash": "",
          "width": 0,
          "height": 0,
          "binaryBytes": 0,
          "currentRefBytes": current_ref_bytes,
          "projectedRefBytes": current_ref_bytes,
          "usageBytes": usage_bytes,
          "inlineFrameBytes": inline_frame_bytes,
          "reasonCode": code,
          "reason": msg,
        }));
      }
    }
  }

  json!({
    "ok": true,
    "mode": "extract",
    "originalUtf8Bytes": content.len(),
    "maxSingleImageBytes": MAX_SINGLE_IMAGE_BYTES,
    "maxOutputUtf8Bytes": MAX_OUTPUT_UTF8_BYTES,
    "truncated": scanned.truncated,
    "items": items,
  })
}

fn parse_selected_ids(raw: &str) -> Result<Vec<usize>, Value> {
  let Ok(Value::Array(items)) = serde_json::from_str::<Value>(raw) else {
    return Err(error_json("INVALID_ARGUMENT", "selected ids must be a JSON array"));
  };
  let mut ids = Vec::with_capacity(items.len());
  let mut seen = HashSet::with_capacity(items.len());
  for item in items {
    let Some(id) = item.as_u64().and_then(|v| usize::try_from(v).ok()) else {
      return Err(error_json("INVALID_ARGUMENT", "each id must be a nonnegative integer"));
    };
    if seen.insert(id) {
      ids.push(id);
    }
  }
  Ok(ids)
}

/// Streams a JSON response that includes a potentially large `"content"` string
/// without constructing an intermediate `serde_json::Value` copy of `"content"`.
fn serialize_response_with_content(meta: Value, content: Option<&str>) -> String {
  let mut out = meta.to_string();
  if let (Some(text), Some(b'}')) = (content, out.as_bytes().last()) {
    out.pop();
    if !out.ends_with('{') {
      out.push(',');
    }
    out.push_str("\"content\":");
    let _ = serde_json::to_writer(unsafe { out.as_mut_vec() }, text);
    out.push('}');
  }
  out
}

fn extract_images_response(
  document_path: &str,
  target_dir: &str,
  content: &str,
  ids_raw: &str,
) -> Result<(Value, Option<String>), Value> {
  let selected_ids = parse_selected_ids(ids_raw)?;
  if selected_ids.is_empty() {
    return Ok((
      json!({
        "ok": true,
        "changed": false,
        "converted": 0,
        "writtenFiles": 0,
        "reusedFiles": 0,
        "skipped": 0,
        "beforeUtf8Bytes": content.len(),
        "afterUtf8Bytes": content.len(),
        "createdDir": "",
        "files": [],
        "errors": [],
      }),
      None,
    ));
  }

  let dir_plan = plan_extract_directory(document_path, target_dir)?;
  let scanned: ScanResult = md_img::scan(content);
  let selected_set: HashSet<usize> = selected_ids.iter().copied().collect();
  for &id in &selected_ids {
    if id >= scanned.occurrences.len() {
      return Err(error_json("INVALID_ARGUMENT", "selected image id out of range"));
    }
  }

  let mut materialized_dir: Option<PathBuf> = None;
  let mut created_dirs: Vec<PathBuf> = Vec::new();
  let mut dedup_paths: HashMap<(String, &'static str), String> = HashMap::new();
  let mut next_attempt: HashMap<(String, &'static str), usize> = HashMap::new();
  let mut edits: Vec<(usize, String)> = Vec::new();
  let mut written_paths: Vec<PathBuf> = Vec::new();
  let mut file_hashes = Vec::new();
  let mut reused_count = 0usize;
  let mut errors: Vec<Value> = Vec::new();

  for (idx, occ) in scanned.occurrences.iter().enumerate() {
    if !selected_set.contains(&occ.id) {
      continue;
    }
    if !md_img::is_data_uri(&occ.src) {
      errors.push(json!({
        "id": occ.id,
        "source": occ.src,
        "code": "NOT_EMBEDDED",
        "message": text("该图片不是内嵌 Base64 图片。", "This image is not an embedded Base64 image."),
      }));
      continue;
    }
    let decoded = match decode_data_image_impl(&occ.src, true, MAX_SINGLE_IMAGE_BYTES as usize) {
      Ok(d) => d,
      Err((code, msg)) => {
        errors.push(json!({
          "id": occ.id,
          "source": "data:…",
          "code": code,
          "message": msg,
        }));
        continue;
      }
    };

    let fmt = decoded.header_info.format;
    let dedup_key = (decoded.sha256_hex.clone(), fmt.mime());
    if let Some(existing_rel) = dedup_paths.get(&dedup_key) {
      edits.push((occ.id, existing_rel.clone()));
      reused_count += 1;
      drop(decoded);
      continue;
    }

    let canonical_target_dir = match materialized_dir.as_ref() {
      Some(dir) => dir.clone(),
      None => {
        let (dir, newly_created) = match materialize_extract_directory(&dir_plan) {
          Ok(res) => res,
          Err(err) => {
            rollback_extracted(&written_paths, &created_dirs);
            return Err(err);
          }
        };
        created_dirs = newly_created;
        materialized_dir = Some(dir.clone());
        dir
      }
    };

    let stem = extract_stem(occ, idx);
    let ext = fmt.extension();
    let attempt_key = (stem.clone(), ext);
    let start_attempt = next_attempt.get(&attempt_key).copied().unwrap_or(0);
    let raw_bytes = decoded.bytes.as_deref().unwrap_or(&[]);
    let (written, next_idx) =
      match write_unique_image_file(&canonical_target_dir, &stem, ext, raw_bytes, start_attempt) {
        Ok(res) => res,
        Err((code, msg)) => {
          drop(decoded);
          errors.push(json!({ "id": occ.id, "source": "data:…", "code": code, "message": msg }));
          continue;
        }
      };
    next_attempt.insert(attempt_key, next_idx);
    drop(decoded);

    let Some(rel_posix) = relative_posix_path(&dir_plan.canonical_doc_dir, &written) else {
      let _ = fs::remove_file(&written);
      errors.push(json!({
        "id": occ.id,
        "source": "data:…",
        "code": "TARGET_OUTSIDE_DOCUMENT",
        "message": text("无法构造相对于当前文档的安全路径。", "Cannot compute a safe path relative to the document."),
      }));
      continue;
    };
    let encoded_rel = md_img::encode_relative_path(&rel_posix);
    // Double-check the generated Markdown path resolves back through core's policy.
    if resolve_document_relative_path(Path::new(document_path), &encoded_rel).is_none() {
      let _ = fs::remove_file(&written);
      errors.push(json!({
        "id": occ.id,
        "source": encoded_rel,
        "code": "TARGET_OUTSIDE_DOCUMENT",
        "message": text("生成的相对路径未通过安全校验。", "Generated relative path failed containment verification."),
      }));
      continue;
    }

    file_hashes.push(dedup_key.0.clone());
    dedup_paths.insert(dedup_key, encoded_rel.clone());
    written_paths.push(written);
    edits.push((occ.id, encoded_rel));
  }

  if edits.is_empty() {
    rollback_extracted(&written_paths, &created_dirs);
    return Ok((
      json!({
        "ok": true,
        "changed": false,
        "converted": 0,
        "writtenFiles": 0,
        "reusedFiles": 0,
        "skipped": errors.len(),
        "beforeUtf8Bytes": content.len(),
        "afterUtf8Bytes": content.len(),
        "createdDir": "",
        "files": [],
        "errors": errors,
      }),
      None,
    ));
  }

  let updated = match md_img::apply_replacements(content, &scanned, &edits) {
    Ok(text) => text,
    Err(msg) => {
      rollback_extracted(&written_paths, &created_dirs);
      return Err(error_json("INTERNAL_ERROR", msg));
    }
  };
  let changed = updated != content;
  if !changed {
    rollback_extracted(&written_paths, &created_dirs);
    return Ok((
      json!({
        "ok": true,
        "changed": false,
        "converted": 0,
        "writtenFiles": 0,
        "reusedFiles": 0,
        "skipped": errors.len(),
        "beforeUtf8Bytes": content.len(),
        "afterUtf8Bytes": content.len(),
        "createdDir": "",
        "files": [],
        "errors": errors,
      }),
      None,
    ));
  }

  let after_bytes = updated.len();
  let files: Vec<String> = written_paths.iter().map(|p| crate::shell_path(p)).collect();
  let created_dir = created_dirs.first().map(|p| crate::shell_path(p)).unwrap_or_default();
  let meta = json!({
    "ok": true,
    "changed": true,
    "converted": edits.len(),
    "writtenFiles": files.len(),
    "reusedFiles": reused_count,
    "skipped": errors.len(),
    "beforeUtf8Bytes": content.len(),
    "afterUtf8Bytes": after_bytes,
    "targetDir": materialized_dir
      .as_ref()
      .map(|p| crate::shell_path(p))
      .unwrap_or_else(|| target_dir.to_string()),
    "createdDir": created_dir,
    "files": files,
    "fileHashes": file_hashes,
    "errors": errors,
  });
  Ok((meta, Some(updated)))
}

// ---------------------------------------------------------------------------
// C ABI exports
// ---------------------------------------------------------------------------

/// Scans Markdown for extractable (`embed == 0`) embedded images without
/// returning Base64 payloads in JSON. Passing `embed != 0` returns an
/// `UNSUPPORTED_OPERATION` error.
///
/// # Safety
///
/// `document_path` must be null or NUL-terminated UTF-8. `content` must point
/// to `content_len` readable bytes (or be null when `content_len == 0`).
#[no_mangle]
pub unsafe extern "C" fn vellora_image_transfer_scan_n(
  document_path: *const c_char,
  content: *const u8,
  content_len: usize,
  embed: i32,
) -> *mut c_char {
  guarded(|| {
    let _document_path = unsafe { from_c(document_path) }?;
    let content = unsafe { from_c_len(content, content_len) }?;
    if embed != 0 {
      return Err(error_json(
        "UNSUPPORTED_OPERATION",
        text("不再支持内嵌扫描模式。", "Embed scan mode is no longer supported."),
      ));
    }
    Ok(scan_extract_json(&content))
  })
}

/// Extracts the selected embedded Base64 images to `target_dir` without
/// overwriting existing files and rewrites Markdown to relative paths.
///
/// # Safety
///
/// `document_path`, `target_dir`, and `selected_ids` must be null or
/// NUL-terminated UTF-8. `content` must point to `content_len` readable bytes.
#[no_mangle]
pub unsafe extern "C" fn vellora_image_transfer_extract_n(
  document_path: *const c_char,
  target_dir: *const c_char,
  content: *const u8,
  content_len: usize,
  selected_ids: *const c_char,
) -> *mut c_char {
  let text = catch_unwind(AssertUnwindSafe(|| {
    let result = (|| -> Result<(Value, Option<String>), Value> {
      let document_path = unsafe { from_c(document_path) }?;
      let target_dir = unsafe { from_c(target_dir) }?;
      let content = unsafe { from_c_len(content, content_len) }?;
      let ids_raw = unsafe { from_c(selected_ids) }?;
      extract_images_response(&document_path, &target_dir, &content, &ids_raw)
    })();
    match result {
      Ok((meta, new_content)) => serialize_response_with_content(meta, new_content.as_deref()),
      Err(err) => err.to_string(),
    }
  }))
  .unwrap_or_else(|_| error_json("PANIC", "native bridge failed").to_string());
  str_to_c(text)
}

#[cfg(test)]
mod tests {
  use super::*;

  // Minimal valid 1x1 PNG bytes.
  const TINY_PNG: &[u8] = &[
    0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, b'I', b'H', b'D', b'R', 0x00,
    0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89, 0x00,
    0x00, 0x00, 0x0A, b'I', b'D', b'A', b'T', 0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00, 0x05, 0x00, 0x01,
    0x0D, 0x0A, 0x2D, 0xB4, 0x00, 0x00, 0x00, 0x00, b'I', b'E', b'N', b'D', 0xAE, 0x42, 0x60, 0x82,
  ];

  fn encode_base64_into(bytes: &[u8], out: &mut String) {
    const TABLE: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let (chunks, rem) = bytes.as_chunks::<3>();
    for chunk in chunks {
      let n = (u32::from(chunk[0]) << 16) | (u32::from(chunk[1]) << 8) | u32::from(chunk[2]);
      out.push(TABLE[((n >> 18) & 0x3F) as usize] as char);
      out.push(TABLE[((n >> 12) & 0x3F) as usize] as char);
      out.push(TABLE[((n >> 6) & 0x3F) as usize] as char);
      out.push(TABLE[(n & 0x3F) as usize] as char);
    }
    if rem.len() == 1 {
      let n = u32::from(rem[0]) << 16;
      out.push(TABLE[((n >> 18) & 0x3F) as usize] as char);
      out.push(TABLE[((n >> 12) & 0x3F) as usize] as char);
      out.push('=');
      out.push('=');
    } else if rem.len() == 2 {
      let n = (u32::from(rem[0]) << 16) | (u32::from(rem[1]) << 8);
      out.push(TABLE[((n >> 18) & 0x3F) as usize] as char);
      out.push(TABLE[((n >> 12) & 0x3F) as usize] as char);
      out.push(TABLE[((n >> 6) & 0x3F) as usize] as char);
      out.push('=');
    }
  }

  fn png_data_uri(bytes: &[u8]) -> String {
    let mut uri = String::from("data:image/png;base64,");
    encode_base64_into(bytes, &mut uri);
    uri
  }

  fn tiny_png_with_extra_byte(tag: u8) -> Vec<u8> {
    let mut bytes = TINY_PNG.to_vec();
    bytes.push(tag);
    bytes
  }

  #[test]
  fn data_image_inspect_and_decode_validates_and_rejects_bad_inputs() {
    let uri = png_data_uri(TINY_PNG);

    let inspected = inspect_data_image(&uri).unwrap();
    assert_eq!(inspected.mime, "image/png");
    assert_eq!(inspected.size, TINY_PNG.len());
    assert!(inspected.path_id.starts_with("data-image:"));

    let decoded = decode_data_image(&uri).unwrap();
    assert_eq!(decoded.bytes, TINY_PNG);
    assert_eq!(decoded.modified_at, inspected.modified_at);

    // SVG must be rejected.
    let svg_uri = "data:image/svg+xml;base64,PHN2Zz48L3N2Zz4=";
    assert_eq!(inspect_data_image(svg_uri).unwrap_err()["code"], "UNSUPPORTED_IMAGE_TYPE");

    // Non-image bytes masquerading as PNG must be rejected.
    let fake_uri = "data:image/png;base64,aGVsbG8gd29ybGQgbm90IGEgcG5n";
    assert_eq!(inspect_data_image(fake_uri).unwrap_err()["code"], "INVALID_IMAGE");

    // Invalid base64 must be rejected.
    assert_eq!(inspect_data_image("data:image/png;base64,***").unwrap_err()["code"], "INVALID_IMAGE");

    // Oversized decoded dimensions (PNG claiming 100000x100000) must be rejected.
    let mut bomb = TINY_PNG.to_vec();
    bomb[16..20].copy_from_slice(&100_000u32.to_be_bytes());
    bomb[20..24].copy_from_slice(&100_000u32.to_be_bytes());
    let bomb_uri = png_data_uri(&bomb);
    assert_eq!(inspect_data_image(&bomb_uri).unwrap_err()["code"], "IMAGE_DIMENSIONS_INVALID");
  }

  #[test]
  fn extract_scan_and_execution_with_security_and_no_overwrite() {
    let root = std::env::temp_dir().join(format!(
      "vellora-img-transfer-test-{}",
      std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()
    ));
    let notes = root.join("notes");
    fs::create_dir_all(&notes).unwrap();
    let doc = notes.join("doc.md");
    let png_uri = png_data_uri(TINY_PNG);
    let expected_hash = format!("{:x}", Sha256::digest(TINY_PNG));

    let md = format!(
      "# Demo\n\n\
       ![Chart]({png_uri} \"Title\")\n\n\
       ![Fake](data:image/png;base64,aGVsbG8gd29ybGQgbm90IGEgcG5n)\n\n\
       ![Local](assets/chart.png)\n\n\
       ```markdown\n\
       ![Example]({png_uri})\n\
       ```\n"
    );
    fs::write(&doc, &md).unwrap();

    let scan = scan_extract_json(&md);
    assert_eq!(scan["ok"], true);
    assert_eq!(scan["mode"], "extract");
    let items = scan["items"].as_array().unwrap();
    assert_eq!(items.len(), 2, "only data: images outside code blocks are reported");
    assert_eq!(items[0]["selectable"], true);
    assert_eq!(items[0]["width"], 1);
    assert_eq!(items[0]["height"], 1);
    assert_eq!(items[0]["contentHash"], expected_hash);
    assert_eq!(items[0]["contentHash"].as_str().unwrap().len(), 64);
    assert_eq!(items[1]["selectable"], false);
    assert_eq!(items[1]["reasonCode"], "INVALID_IMAGE");

    // Relative document_path must be rejected explicitly.
    let rel_err = extract_images_response("notes/doc.md", "extracted", &md, "[0]").unwrap_err();
    assert_eq!(rel_err["code"], "INVALID_ARGUMENT");

    let doc_str = doc.to_str().unwrap();

    // Extracting outside document dir must be rejected.
    let outside_err = extract_images_response(doc_str, root.to_str().unwrap(), &md, "[0]").unwrap_err();
    assert_eq!(outside_err["code"], "TARGET_OUTSIDE_DOCUMENT");

    // Pre-create Chart.png in existing extract dir to verify no-overwrite collision handling and empty createdDir.
    let out_dir = notes.join("extracted");
    fs::create_dir(&out_dir).unwrap();
    let existing = out_dir.join("Chart.png");
    fs::write(&existing, b"existing-do-not-touch").unwrap();

    let (extract_meta, extracted_md) =
      extract_images_response(doc_str, out_dir.to_str().unwrap(), &md, "[0]").unwrap();
    assert_eq!(extract_meta["ok"], true);
    assert_eq!(extract_meta["changed"], true);
    assert_eq!(extract_meta["writtenFiles"], 1);
    assert_eq!(extract_meta["fileHashes"], json!([expected_hash]));
    assert_eq!(extract_meta["createdDir"], "");
    let files = extract_meta["files"].as_array().unwrap();
    assert_eq!(files.len(), 1);
    let written_path = PathBuf::from(files[0].as_str().unwrap());
    assert!(written_path.is_absolute(), "{written_path:?}");
    assert_eq!(fs::read(&written_path).unwrap(), TINY_PNG);
    // Original colliding file untouched!
    assert_eq!(fs::read(&existing).unwrap(), b"existing-do-not-touch");
    let extracted_md = extracted_md.unwrap();
    assert!(extracted_md.contains("![Chart](extracted/Chart-2.png \"Title\")"), "{extracted_md}");
    assert!(extracted_md.contains(&format!("```markdown\n![Example]({png_uri})\n```")));

    let _ = fs::remove_dir_all(&root);
  }

  #[test]
  fn reserved_windows_names_are_sanitized_and_rejected_for_extract_dirs() {
    assert_eq!(sanitize_filename_stem("CON.backup", 0), "image-1");
    assert_eq!(sanitize_filename_stem("NUL.foo", 1), "image-2");
    assert_eq!(sanitize_filename_stem("LPT1.assets", 2), "image-3");
    assert_eq!(sanitize_filename_stem("COM0.png", 3), "COM0.png");
    assert_eq!(sanitize_filename_stem("lpt0.assets", 4), "lpt0.assets");
    assert_eq!(sanitize_filename_stem("COM\u{00B9}", 5), "image-6");
    assert_eq!(sanitize_filename_stem("LPT\u{00B2}.backup", 6), "image-7");
    assert_eq!(sanitize_filename_stem("com\u{00B3}", 7), "image-8");
    assert_eq!(sanitize_filename_stem("safe\u{202E}gnp", 8), "safe-gnp");
    assert_eq!(sanitize_filename_stem("\u{200E}图表\u{200F}", 9), "图表");
    assert_eq!(sanitize_filename_stem("café-x\u{00B2}", 10), "café-x\u{00B2}");
    assert_eq!(sanitize_filename_stem("console.backup", 3), "console.backup");

    let root = std::env::temp_dir().join(format!(
      "vellora-reserved-dir-test-{}",
      std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()
    ));
    fs::create_dir_all(&root).unwrap();
    let doc = root.join("doc.md");
    fs::write(&doc, "").unwrap();
    let doc_str = doc.to_str().unwrap();

    for bad_dir in [
      "CON.backup",
      "NUL.foo",
      "LPT1.assets",
      "sub/CON.backup",
      "COM\u{00B9}",
      "LPT\u{00B2}.assets",
      "com\u{00B3}",
      "assets\u{202E}dir",
      "sub/\u{2066}dir\u{2069}",
    ] {
      let err = plan_extract_directory(doc_str, bad_dir).unwrap_err();
      assert_eq!(err["code"], "INVALID_TARGET_DIR", "dir={bad_dir:?}: {err}");
    }

    for dir in ["图片-café", "COM0", "LPT0.assets"] {
      let ok_plan = plan_extract_directory(doc_str, dir).unwrap();
      assert_eq!(ok_plan.pending_segments, vec![dir.to_string()]);
    }

    let _ = fs::remove_dir_all(&root);
  }

  #[test]
  fn extract_same_stem_images_increments_and_reports_created_dir() {
    let root = std::env::temp_dir().join(format!(
      "vellora-same-stem-test-{}",
      std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()
    ));
    fs::create_dir_all(&root).unwrap();
    let doc = root.join("doc.md");
    let u1 = png_data_uri(&tiny_png_with_extra_byte(1));
    let u2 = png_data_uri(&tiny_png_with_extra_byte(2));
    let u3 = png_data_uri(&tiny_png_with_extra_byte(3));
    let md = format!("![Shot]({u1})\n![Shot]({u2})\n![Shot]({u3})\n");
    fs::write(&doc, &md).unwrap();

    let (meta, updated) =
      extract_images_response(doc.to_str().unwrap(), "nested/shots", &md, "[0,1,2]").unwrap();
    assert_eq!(meta["ok"], true);
    assert_eq!(meta["writtenFiles"], 3);
    assert_eq!(meta["files"].as_array().unwrap().len(), 3);
    let created_dir = meta["createdDir"].as_str().unwrap();
    assert!(!created_dir.is_empty());
    assert!(Path::new(created_dir).ends_with("nested"), "{created_dir}");
    let updated = updated.unwrap();
    assert_eq!(
      updated,
      "![Shot](nested/shots/Shot.png)\n![Shot](nested/shots/Shot-2.png)\n![Shot](nested/shots/Shot-3.png)\n"
    );

    // Pre-existing collision in the middle (Shot-2.png) is skipped via AlreadyExists fallback.
    let pre = root.join("pre");
    fs::create_dir(&pre).unwrap();
    fs::write(pre.join("Shot-2.png"), b"keep-me").unwrap();
    let (meta2, updated2) = extract_images_response(doc.to_str().unwrap(), "pre", &md, "[0,1,2]").unwrap();
    assert_eq!(meta2["createdDir"], "");
    assert_eq!(meta2["writtenFiles"], 3);
    assert_eq!(fs::read(pre.join("Shot-2.png")).unwrap(), b"keep-me");
    assert_eq!(
      updated2.unwrap(),
      "![Shot](pre/Shot.png)\n![Shot](pre/Shot-3.png)\n![Shot](pre/Shot-4.png)\n"
    );

    let _ = fs::remove_dir_all(&root);
  }

  #[test]
  fn rollback_removes_written_files_and_empty_created_dirs() {
    let root = std::env::temp_dir().join(format!(
      "vellora-rollback-test-{}",
      std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()
    ));
    fs::create_dir_all(&root).unwrap();
    let a = root.join("a");
    let b = a.join("b");
    fs::create_dir_all(&b).unwrap();
    let f1 = b.join("one.png");
    let f2 = b.join("two.png");
    fs::write(&f1, TINY_PNG).unwrap();
    fs::write(&f2, TINY_PNG).unwrap();

    rollback_extracted(&[f1.clone(), f2.clone()], &[a.clone(), b.clone()]);
    assert!(!f1.exists());
    assert!(!f2.exists());
    assert!(!b.exists());
    assert!(!a.exists());
    assert!(root.exists());

    // Non-empty directory with pre-existing file is preserved.
    fs::create_dir_all(&a).unwrap();
    let keep = a.join("keep.txt");
    fs::write(&keep, b"keep").unwrap();
    let orphan = a.join("orphan.png");
    fs::write(&orphan, TINY_PNG).unwrap();
    rollback_extracted(std::slice::from_ref(&orphan), std::slice::from_ref(&a));
    assert!(!orphan.exists());
    assert!(keep.exists());
    assert!(a.exists());

    let _ = fs::remove_dir_all(&root);
  }

  #[test]
  fn c_abi_image_endpoints_support_data_uris_and_extract_round_trip() {
    use std::ffi::{CStr, CString};

    let read_c = |ptr: *mut c_char| -> Value {
      assert!(!ptr.is_null());
      let text = unsafe { CStr::from_ptr(ptr).to_str().unwrap().to_owned() };
      unsafe { crate::vellora_free(ptr) };
      serde_json::from_str(&text).unwrap()
    };

    let uri = png_data_uri(TINY_PNG);
    let empty_doc = CString::new("").unwrap();
    let c_uri = CString::new(uri.as_str()).unwrap();

    // vellora_image resolves data URI without requiring a saved document path.
    let resolved = read_c(unsafe { crate::vellora_image(empty_doc.as_ptr(), c_uri.as_ptr()) });
    assert_eq!(resolved["ok"], true, "{resolved}");
    assert_eq!(resolved["mime"], "image/png");
    assert_eq!(resolved["bytes"], TINY_PNG.len());
    assert!(resolved["path"].as_str().unwrap().starts_with("data-image:"));
    let modified_at = resolved["modifiedAt"].as_str().unwrap().to_string();
    assert!(modified_at.starts_with("inline:"));

    // vellora_image_stat matches without returning a filesystem path.
    let stat = read_c(unsafe { crate::vellora_image_stat(empty_doc.as_ptr(), c_uri.as_ptr()) });
    assert_eq!(stat["ok"], true, "{stat}");
    assert_eq!(stat["size"], TINY_PNG.len());
    assert_eq!(stat["modifiedAt"], modified_at);
    assert!(stat.get("path").is_none());

    // vellora_image_read decodes raw bytes and omits path.
    let mut data: *mut u8 = std::ptr::null_mut();
    let mut len: usize = 0;
    let status =
      read_c(unsafe { crate::vellora_image_read(empty_doc.as_ptr(), c_uri.as_ptr(), &mut data, &mut len) });
    assert_eq!(status["ok"], true, "{status}");
    assert_eq!(status["mime"], "image/png");
    assert_eq!(status["modifiedAt"], modified_at);
    assert!(status.get("path").is_none());
    let decoded = unsafe { std::slice::from_raw_parts(data, len) }.to_vec();
    unsafe { crate::vellora_free_bytes(data, len) };
    assert_eq!(decoded, TINY_PNG);

    // SVG data URI is rejected across all three image endpoints.
    let svg = CString::new("data:image/svg+xml;base64,PHN2Zz48L3N2Zz4=").unwrap();
    assert_eq!(
      read_c(unsafe { crate::vellora_image(empty_doc.as_ptr(), svg.as_ptr()) })["code"],
      "UNSUPPORTED_IMAGE_TYPE"
    );

    // End-to-end C ABI scan -> extract test with HTML single-quoted src & dedup.
    let root = std::env::temp_dir().join(format!(
      "vellora-cabi-img-{}",
      std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()
    ));
    fs::create_dir_all(&root).unwrap();
    let doc = root.join("doc.md");
    let embedded = format!("![one]({uri}) and <img src='{uri}' alt='two'>\n");
    fs::write(&doc, &embedded).unwrap();

    let c_doc = CString::new(doc.to_str().unwrap()).unwrap();

    // Embed scan mode (embed=1) is rejected as unsupported.
    let embed_scan_v =
      read_c(unsafe { vellora_image_transfer_scan_n(c_doc.as_ptr(), embedded.as_ptr(), embedded.len(), 1) });
    assert_eq!(embed_scan_v["ok"], false, "{embed_scan_v}");
    assert_eq!(embed_scan_v["code"], "UNSUPPORTED_OPERATION");

    // Extract scan mode (embed=0) returns both embedded images with full contentHash.
    let scan_v =
      read_c(unsafe { vellora_image_transfer_scan_n(c_doc.as_ptr(), embedded.as_ptr(), embedded.len(), 0) });
    assert_eq!(scan_v["ok"], true, "{scan_v}");
    let items = scan_v["items"].as_array().unwrap();
    assert_eq!(items.len(), 2);
    assert_eq!(items[0]["contentHash"], items[1]["contentHash"]);
    assert_eq!(items[0]["contentHash"].as_str().unwrap().len(), 64);

    let ids = CString::new("[0,1]").unwrap();
    let out_dir = CString::new("images").unwrap();
    let extract_v = read_c(unsafe {
      vellora_image_transfer_extract_n(
        c_doc.as_ptr(),
        out_dir.as_ptr(),
        embedded.as_ptr(),
        embedded.len(),
        ids.as_ptr(),
      )
    });
    assert_eq!(extract_v["ok"], true, "{extract_v}");
    assert_eq!(extract_v["writtenFiles"], 1);
    assert_eq!(extract_v["reusedFiles"], 1);
    assert!(!extract_v["createdDir"].as_str().unwrap().is_empty());
    let files = extract_v["files"].as_array().unwrap();
    assert_eq!(files.len(), 1);
    assert!(Path::new(files[0].as_str().unwrap()).is_file());
    let extracted = extract_v["content"].as_str().unwrap();
    assert_eq!(extracted, "![one](images/one.png) and <img src='images/one.png' alt='two'>\n");

    let _ = fs::remove_dir_all(&root);
  }
}
