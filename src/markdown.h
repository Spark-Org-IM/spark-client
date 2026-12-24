#pragma once

#include <cstddef>
#include <string>
#include <utility>

namespace spark {

// Formatting actions shared by the forum Markdown toolbars of every desktop
// frontend. The operations mirror Flarum's Markdown composer: they only wrap
// or prefix the selected text, with no hidden rich-text model that could drift
// from what gets sent to the server.
enum class MarkdownAction {
  Bold,
  Italic,
  Heading,
  Bullet,
  Numbered,
  Quote,
  Code,
  Link,
};

bool ParseMarkdownAction(const std::string& id, MarkdownAction& action);
const char* MarkdownActionId(MarkdownAction action);

struct MarkdownResult {
  std::string text;
  // Byte offsets into `text`, always UTF-8 boundaries.
  std::size_t selectionStart = 0;
  std::size_t selectionEnd = 0;
};

// Applies `action` to the UTF-8 range [start, end) of `text`. Out-of-range
// offsets are clamped; markers are plain ASCII so byte offsets stay valid.
MarkdownResult ApplyMarkdownAction(const std::string& text, std::size_t start,
                                   std::size_t end, MarkdownAction action);

// Finds the non-whitespace word under `cursor` (used by the TUI, which has a
// caret but no selection). Returns [cursor, cursor) when the caret is not on a
// word, so an inline action inserts an empty pair around the caret.
std::pair<std::size_t, std::size_t> MarkdownWordAt(const std::string& text,
                                                   std::size_t cursor);

}  // namespace spark
