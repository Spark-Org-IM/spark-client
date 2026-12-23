#include "markdown.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <utility>
#include <vector>

namespace spark {
namespace {

bool IsSpace(char c) {
  return std::isspace(static_cast<unsigned char>(c)) != 0;
}

std::pair<std::size_t, std::size_t> Bounds(const std::string& text,
                                           std::size_t start,
                                           std::size_t end) {
  if (start > end) std::swap(start, end);
  start = std::min(start, text.size());
  end = std::min(end, text.size());
  return {start, end};
}

std::vector<std::string> SplitLines(const std::string& block) {
  std::vector<std::string> lines;
  std::size_t from = 0;
  while (true) {
    const std::size_t next = block.find('\n', from);
    if (next == std::string::npos) {
      lines.push_back(block.substr(from));
      break;
    }
    lines.push_back(block.substr(from, next - from));
    from = next + 1;
  }
  return lines;
}

std::string JoinLines(const std::vector<std::string>& lines) {
  std::string out;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    if (i != 0) out.push_back('\n');
    out += lines[i];
  }
  return out;
}

bool IsBlank(const std::string& line) {
  for (const char c : line) {
    if (!IsSpace(c)) return false;
  }
  return true;
}

// Returns the length of a line prefix that matches `kind`, or 0.
enum class PrefixKind { Heading, Bullet, Quote, Numbered };

std::size_t PrefixLength(const std::string& line, PrefixKind kind) {
  switch (kind) {
    case PrefixKind::Heading: {
      std::size_t count = 0;
      while (count < line.size() && count < 6 && line[count] == '#') ++count;
      if (count == 0 || count >= line.size() || line[count] != ' ') return 0;
      return count + 1;
    }
    case PrefixKind::Bullet:
      if (line.size() >= 2 &&
          (line[0] == '-' || line[0] == '*' || line[0] == '+') &&
          line[1] == ' ') {
        return 2;
      }
      return 0;
    case PrefixKind::Quote:
      if (!line.empty() && line[0] == '>') {
        return line.size() >= 2 && line[1] == ' ' ? 2 : 1;
      }
      return 0;
    case PrefixKind::Numbered: {
      std::size_t i = 0;
      while (i < line.size() && std::isdigit(static_cast<unsigned char>(
                                     line[i])) != 0) {
        ++i;
      }
      if (i == 0 || i + 1 >= line.size() || line[i] != '.' ||
          line[i + 1] != ' ') {
        return 0;
      }
      return i + 2;
    }
  }
  return 0;
}

MarkdownResult ToggleWrap(const std::string& text, std::size_t start,
                          std::size_t end, const std::string& marker) {
  const std::string selected = text.substr(start, end - start);
  const bool before =
      start >= marker.size() &&
      text.compare(start - marker.size(), marker.size(), marker) == 0;
  const bool after = end + marker.size() <= text.size() &&
                     text.compare(end, marker.size(), marker) == 0;
  if (before && after) {
    const std::size_t inner = start - marker.size();
    std::string out = text.substr(0, inner) + selected +
                      text.substr(end + marker.size());
    return {out, inner, inner + selected.size()};
  }
  std::string out = text.substr(0, start) + marker + selected + marker +
                    text.substr(end);
  const std::size_t inner = start + marker.size();
  return {out, inner, inner + selected.size()};
}

MarkdownResult InsertLink(const std::string& text, std::size_t start,
                          std::size_t end) {
  const std::string selected = text.substr(start, end - start);
  const std::string label = selected.empty() ? "text" : selected;
  const std::string url = "https://";
  const std::string replacement = "[" + label + "](" + url + ")";
  std::string out = text.substr(0, start) + replacement + text.substr(end);
  const std::size_t urlStart = start + 1 + label.size() + 2;
  return {out, urlStart, urlStart + url.size()};
}

MarkdownResult InsertCode(const std::string& text, std::size_t start,
                          std::size_t end) {
  const std::string selected = text.substr(start, end - start);
  if (!selected.empty() && selected.find('\n') == std::string::npos) {
    const std::string replacement = "`" + selected + "`";
    std::string out = text.substr(0, start) + replacement + text.substr(end);
    return {out, start + 1, start + 1 + selected.size()};
  }
  const std::string prefix =
      (start > 0 && text[start - 1] != '\n') ? "\n" : "";
  const std::string suffix =
      (end < text.size() && text[end] != '\n') ? "\n" : "";
  std::string body = selected;
  while (!body.empty() && body.back() == '\n') body.pop_back();
  const std::string replacement =
      prefix + "```\n" + body + "\n```" + suffix;
  std::string out = text.substr(0, start) + replacement + text.substr(end);
  const std::size_t bodyStart = start + prefix.size() + 4;
  return {out, bodyStart, bodyStart + body.size()};
}

MarkdownResult ToggleLinePrefix(const std::string& text, std::size_t start,
                                std::size_t end, PrefixKind kind,
                                const std::string& prefix,
                                bool numbered) {
  const std::pair<std::size_t, std::size_t> bounds = Bounds(text, start, end);
  std::size_t from = bounds.first;
  while (from > 0 && text[from - 1] != '\n') --from;
  std::size_t to = bounds.second;
  if (bounds.second > bounds.first && to > 0 && text[to - 1] == '\n') --to;
  while (to < text.size() && text[to] != '\n') ++to;

  const std::vector<std::string> lines =
      SplitLines(text.substr(from, to - from));
  bool anyNonBlank = false;
  bool allPrefixed = true;
  for (const std::string& line : lines) {
    if (IsBlank(line)) continue;
    anyNonBlank = true;
    if (PrefixLength(line, kind) == 0) allPrefixed = false;
  }
  allPrefixed = allPrefixed && anyNonBlank;

  std::vector<std::string> updated;
  updated.reserve(lines.size());
  int number = 1;
  for (const std::string& line : lines) {
    const std::size_t existing = PrefixLength(line, kind);
    if (allPrefixed) {
      updated.push_back(existing == 0 ? line : line.substr(existing));
    } else if (existing != 0) {
      updated.push_back(line);
    } else if (numbered && IsBlank(line)) {
      updated.push_back(line);
    } else if (numbered) {
      updated.push_back(std::to_string(number++) + ". " + line);
    } else {
      updated.push_back(prefix + line);
    }
  }
  const std::string replaced = JoinLines(updated);
  std::string out =
      text.substr(0, from) + replaced + text.substr(to);
  const std::size_t cursorEnd =
      std::min(from + replaced.size(), out.size());
  return {out, from, cursorEnd};
}

}  // namespace

bool ParseMarkdownAction(const std::string& id, MarkdownAction& action) {
  if (id == "bold") {
    action = MarkdownAction::Bold;
  } else if (id == "italic") {
    action = MarkdownAction::Italic;
  } else if (id == "heading") {
    action = MarkdownAction::Heading;
  } else if (id == "bullet") {
    action = MarkdownAction::Bullet;
  } else if (id == "numbered") {
    action = MarkdownAction::Numbered;
  } else if (id == "quote") {
    action = MarkdownAction::Quote;
  } else if (id == "code") {
    action = MarkdownAction::Code;
  } else if (id == "link") {
    action = MarkdownAction::Link;
  } else {
    return false;
  }
  return true;
}

const char* MarkdownActionId(MarkdownAction action) {
  switch (action) {
    case MarkdownAction::Bold: return "bold";
    case MarkdownAction::Italic: return "italic";
    case MarkdownAction::Heading: return "heading";
    case MarkdownAction::Bullet: return "bullet";
    case MarkdownAction::Numbered: return "numbered";
    case MarkdownAction::Quote: return "quote";
    case MarkdownAction::Code: return "code";
    case MarkdownAction::Link: return "link";
  }
  return "bold";
}

MarkdownResult ApplyMarkdownAction(const std::string& text, std::size_t start,
                                   std::size_t end, MarkdownAction action) {
  const std::pair<std::size_t, std::size_t> bounds = Bounds(text, start, end);
  start = bounds.first;
  end = bounds.second;
  switch (action) {
    case MarkdownAction::Bold:
      return ToggleWrap(text, start, end, "**");
    case MarkdownAction::Italic:
      return ToggleWrap(text, start, end, "*");
    case MarkdownAction::Link:
      return InsertLink(text, start, end);
    case MarkdownAction::Code:
      return InsertCode(text, start, end);
    case MarkdownAction::Heading:
      return ToggleLinePrefix(text, start, end, PrefixKind::Heading, "## ",
                              false);
    case MarkdownAction::Bullet:
      return ToggleLinePrefix(text, start, end, PrefixKind::Bullet, "- ",
                              false);
    case MarkdownAction::Quote:
      return ToggleLinePrefix(text, start, end, PrefixKind::Quote, "> ",
                              false);
    case MarkdownAction::Numbered:
      return ToggleLinePrefix(text, start, end, PrefixKind::Numbered, "",
                              true);
  }
  return {text, start, end};
}

std::pair<std::size_t, std::size_t> MarkdownWordAt(const std::string& text,
                                                   std::size_t cursor) {
  cursor = std::min(cursor, text.size());
  const auto isWordByte = [&text](std::size_t index) {
    if (index >= text.size()) return false;
    const unsigned char c = static_cast<unsigned char>(text[index]);
    // Continuation bytes belong to the word that started before them.
    if ((c & 0xC0) == 0x80) return true;
    return std::isspace(c) == 0;
  };
  if (cursor < text.size() && !isWordByte(cursor)) return {cursor, cursor};
  if (cursor == text.size() && cursor > 0 && !isWordByte(cursor - 1)) {
    return {cursor, cursor};
  }
  std::size_t from = cursor;
  while (from > 0 && isWordByte(from - 1)) --from;
  // Do not start in the middle of a multi-byte code point.
  while (from < text.size() &&
         (static_cast<unsigned char>(text[from]) & 0xC0) == 0x80) {
    ++from;
  }
  std::size_t to = cursor;
  while (to < text.size() && isWordByte(to)) ++to;
  return {from, to};
}

}  // namespace spark
