#include "forum/text.h"

#include <algorithm>
#include <cstdint>
#include <sstream>
#include <utility>

namespace spark::forum_ext {
namespace {

bool IsCombining(char32_t cp) {
  return (cp >= 0x0300 && cp <= 0x036F) ||
         (cp >= 0x1AB0 && cp <= 0x1AFF) ||
         (cp >= 0x1DC0 && cp <= 0x1DFF) ||
         (cp >= 0x20D0 && cp <= 0x20FF) ||
         (cp >= 0xFE20 && cp <= 0xFE2F) ||
         (cp >= 0x200B && cp <= 0x200F) || cp == 0xFEFF;
}

bool IsWide(char32_t cp) {
  return (cp >= 0x1100 && cp <= 0x115F) ||
         (cp >= 0x2329 && cp <= 0x232A) ||
         (cp >= 0x2E80 && cp <= 0x303E) ||
         (cp >= 0x3041 && cp <= 0x33FF) ||
         (cp >= 0x3400 && cp <= 0x4DBF) ||
         (cp >= 0x4E00 && cp <= 0x9FFF) ||
         (cp >= 0xA000 && cp <= 0xA4CF) ||
         (cp >= 0xA960 && cp <= 0xA97F) ||
         (cp >= 0xAC00 && cp <= 0xD7A3) ||
         (cp >= 0xF900 && cp <= 0xFAFF) ||
         (cp >= 0xFE10 && cp <= 0xFE19) ||
         (cp >= 0xFE30 && cp <= 0xFE6F) ||
         (cp >= 0xFF00 && cp <= 0xFF60) ||
         (cp >= 0xFFE0 && cp <= 0xFFE6) ||
         (cp >= 0x1F300 && cp <= 0x1F64F) ||
         (cp >= 0x1F900 && cp <= 0x1F9FF) ||
         (cp >= 0x20000 && cp <= 0x3FFFD);
}

std::string NormalizePlainText(const std::string& input) {
  const auto lines = SplitLines(input);
  std::string out;
  bool pending_blank = false;
  for (const auto& line : lines) {
    const std::string trimmed = Trim(line);
    if (trimmed.empty()) {
      if (!out.empty()) pending_blank = true;
      continue;
    }
    if (!out.empty()) out += pending_blank ? "\n\n" : "\n";
    out += trimmed;
    pending_blank = false;
  }
  return out;
}

}  // namespace

std::size_t Utf8Decode(const std::string& s, std::size_t i, char32_t& cp) {
  if (i >= s.size()) {
    cp = 0;
    return 0;
  }
  const auto c = static_cast<unsigned char>(s[i]);
  if (c < 0x80) {
    cp = c;
    return 1;
  }
  int n = 0;
  char32_t v = 0;
  if ((c & 0xE0) == 0xC0) {
    n = 2;
    v = c & 0x1F;
  } else if ((c & 0xF0) == 0xE0) {
    n = 3;
    v = c & 0x0F;
  } else if ((c & 0xF8) == 0xF0) {
    n = 4;
    v = c & 0x07;
  } else {
    cp = 0xFFFD;
    return 1;
  }
  if (i + static_cast<std::size_t>(n) > s.size()) {
    cp = 0xFFFD;
    return 1;
  }
  for (int k = 1; k < n; ++k) {
    const auto cc = static_cast<unsigned char>(s[i + k]);
    if ((cc & 0xC0) != 0x80) {
      cp = 0xFFFD;
      return 1;
    }
    v = (v << 6) | (cc & 0x3F);
  }
  cp = v;
  return static_cast<std::size_t>(n);
}

std::size_t CodePointWidth(char32_t cp) {
  if (cp == 0) return 0;
  if (cp < 32 || (cp >= 0x7F && cp < 0xA0)) return 0;
  if (IsCombining(cp)) return 0;
  if (IsWide(cp)) return 2;
  return 1;
}

int DisplayWidth(const std::string& text) {
  int width = 0;
  for (std::size_t i = 0; i < text.size();) {
    char32_t cp = 0;
    const std::size_t consumed = Utf8Decode(text, i, cp);
    if (consumed == 0) break;
    width += static_cast<int>(CodePointWidth(cp));
    i += consumed;
  }
  return width;
}

std::vector<std::string> WrapText(const std::string& text, std::size_t width) {
  if (width < 1) width = 1;
  std::vector<std::string> out;
  std::string line;
  std::size_t line_width = 0;

  for (std::size_t i = 0; i < text.size();) {
    if (text[i] == '\n') {
      out.push_back(line);
      line.clear();
      line_width = 0;
      ++i;
      continue;
    }
    char32_t cp = 0;
    const std::size_t n = Utf8Decode(text, i, cp);
    const std::size_t w = CodePointWidth(cp);
    if (line_width + w > width && !line.empty()) {
      out.push_back(line);
      line.clear();
      line_width = 0;
    }
    line.append(text, i, n);
    line_width += w;
    i += n;
  }
  out.push_back(line);
  return out;
}

std::vector<std::string> SplitLines(const std::string& text) {
  std::vector<std::string> out;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) out.push_back(line);
  if (!text.empty() && text.back() == '\n') out.emplace_back();
  return out;
}

std::string Trim(const std::string& s) {
  const auto begin = s.find_first_not_of(" \t\r\n");
  if (begin == std::string::npos) return {};
  const auto end = s.find_last_not_of(" \t\r\n");
  return s.substr(begin, end - begin + 1);
}

std::string ToLower(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

std::string Tr(const std::string& zh, const std::string& en,
               const std::string& lang) {
  return ToLower(Trim(lang)).rfind("en", 0) == 0 ? en : zh;
}

std::string DecodeHtmlEntities(const std::string& input) {
  static const std::pair<const char*, const char*> kEntities[] = {
      {"&amp;", "&"},   {"&lt;", "<"},    {"&gt;", ">"},
      {"&quot;", "\""}, {"&#39;", "'"},   {"&#x27;", "'"},
      {"&apos;", "'"},  {"&nbsp;", " "},  {"&mdash;", "\xE2\x80\x94"},
      {"&ndash;", "\xE2\x80\x93"},        {"&hellip;", "\xE2\x80\xA6"},
  };

  std::string out = input;
  for (const auto& [from, to] : kEntities) {
    const std::size_t from_len = std::char_traits<char>::length(from);
    const std::size_t to_len = std::char_traits<char>::length(to);
    std::size_t position = 0;
    while ((position = out.find(from, position)) != std::string::npos) {
      out.replace(position, from_len, to);
      position += to_len;
    }
  }
  return out;
}

std::string StripHtml(const std::string& html) {
  std::string stripped;
  stripped.reserve(html.size());

  for (std::size_t i = 0; i < html.size();) {
    if (html[i] != '<') {
      stripped.push_back(html[i++]);
      continue;
    }

    const std::size_t end = html.find('>', i);
    if (end == std::string::npos) {
      stripped.append(html, i, std::string::npos);
      break;
    }

    std::string tag = ToLower(Trim(html.substr(i + 1, end - i - 1)));
    if (!tag.empty() && tag.front() == '/') tag.erase(0, 1);
    const std::size_t attributes = tag.find_first_of(" \t\r\n/");
    if (attributes != std::string::npos) tag.erase(attributes);

    if (tag == "br" || tag == "p" || tag == "div" || tag == "li" ||
        tag == "tr" || tag == "blockquote" || tag == "pre" || tag == "h1" ||
        tag == "h2" || tag == "h3" || tag == "h4" || tag == "h5" ||
        tag == "h6") {
      stripped.push_back('\n');
    }

    i = end + 1;
  }

  return NormalizePlainText(DecodeHtmlEntities(stripped));
}

}  // namespace spark::forum_ext
