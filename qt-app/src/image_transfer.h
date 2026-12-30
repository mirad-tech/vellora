// Native image embed & extract workflow for Markdown documents.
// Scans real Markdown/HTML image references through the Rust bridge (never
// touching code blocks/spans, math, comments, or frontmatter), lets the user
// select individual, multiple, or all eligible images with live UTF-8 size
// estimation, and returns the updated Markdown or std::nullopt on cancel / no-op.
#pragma once

#include <optional>

#include <QString>

class QWidget;

namespace image_transfer {

std::optional<QString> run(QWidget* parent, const QString& path, const QString& markdown, bool embed);

}  // namespace image_transfer
