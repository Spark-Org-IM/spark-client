#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace spark::forum_ext {

// The handful of text helpers the forum extension needs. They are copies of
// the ones in the core's util.h: an extension must not link against
// spark_core, so it carries its own copy instead of reaching into the host's
// private symbols.

// Decodes one UTF-8 code point at `i`. Returns the number of bytes consumed,
// or 0 at the end of the string.
std::size_t Utf8Decode(const std::string& s, std::size_t i, char32_t& cp);

// Terminal columns occupied by one code point (0, 1 or 2).
std::size_t CodePointWidth(char32_t cp);

// Terminal columns occupied by a UTF-8 string.
int DisplayWidth(const std::string& text);

// Hard-wraps on width, keeping existing newlines.
std::vector<std::string> WrapText(const std::string& text, std::size_t width);

std::vector<std::string> SplitLines(const std::string& text);

std::string Trim(const std::string& s);

std::string ToLower(std::string s);

std::string DecodeHtmlEntities(const std::string& input);

// Collapses HTML block tags into blank-line separated plain text.
std::string StripHtml(const std::string& html);

// Picks the English string when `lang` starts with "en", the Chinese one
// otherwise. A local copy of the core's Tr(): an extension cannot link
// spark_core.
std::string Tr(const std::string& zh, const std::string& en,
               const std::string& lang);

}  // namespace spark::forum_ext
