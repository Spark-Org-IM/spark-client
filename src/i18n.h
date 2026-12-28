#pragma once

#include <string>
#include <vector>

namespace spark {

// True for English tags such as "en", "en-us", "en-US", "en-gb".
bool IsEnglish(const std::string& lang);

// Picks the text for `lang` from the gettext-style catalogs in po/.
// `en` is the gettext msgid; `zh` is the Chinese fallback used when no
// translation is loaded. New code should prefer this overload:
//   Tr("Chinese", "English", lang)
//   Tr("Chinese", "English")  // uses the active UI language
std::string Tr(const std::string& zh, const std::string& en,
               const std::string& lang);
std::string Tr(const std::string& zh, const std::string& en);

// Sets the language used by the two-argument Tr(zh, en). Frontends call this
// when the resolved UI language changes so background/core errors follow it.
void SetTranslationLanguage(const std::string& lang);
std::string TranslationLanguage();

// Best-effort system UI language from LC_ALL / LC_MESSAGES / LANGUAGE / LANG.
// Returns a BCP 47-like tag such as "en-us", "zh-cn", "de-de"; returns an empty
// string for C / POSIX locales.
std::string SystemLanguageTag();

// Resolves a stored preference ("system", "en-us", "zh-cn", ...) against the
// languages the server offers. Unknown tags fall back to `fallback`, then to
// the first available language, then "zh-cn".
std::string ResolveLanguageTag(const std::string& preference,
                               const std::vector<std::string>& available,
                               const std::string& fallback);

// Native display name for a language tag ("English", "中文", "Deutsch", or the
// tag itself when unknown).
std::string LanguageDisplayName(const std::string& tag,
                                const std::string& uiLang);

// BCP 47 tags for the translation catalogs shipped with the client (always
// includes English, the source language). Used by frontends when they build a
// language picker without a server-provided list.
std::vector<std::string> AvailableLanguageTags();

// Drops the in-memory catalog cache (used by tests and language changes in
// development builds).
void ClearTranslationCache();

}  // namespace spark
