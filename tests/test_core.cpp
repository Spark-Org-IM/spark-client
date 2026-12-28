#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "api/models.h"
#include "config.h"
#include "i18n.h"
#include "markdown.h"
#include "push/distributor.h"
#include "push/payload.h"
#include "shortcut.h"
#include "service_source.h"
#include "ui/render_detail.h"
#include "util.h"

namespace {

int g_failures = 0;

void Check(bool condition, const char* expression, int line) {
  if (condition) return;
  std::fprintf(stderr, "FAIL line %d: %s\n", line, expression);
  ++g_failures;
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

std::string TempPath(const char* name) {
  return (std::filesystem::temp_directory_path() / name).string();
}

std::string ReadFile(const std::string& path) {
  std::ifstream in(path);
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

void SetEnvVar(const char* name, const std::string& value) {
#ifdef _WIN32
  _putenv_s(name, value.c_str());
#else
  if (value.empty()) {
    unsetenv(name);
  } else {
    setenv(name, value.c_str(), 1);
  }
#endif
}

}  // namespace

int main() {
  using namespace spark;

  // UTF-8 helpers -----------------------------------------------------------
  {
    const std::string text = "a中b";
    char32_t cp = 0;
    CHECK(Utf8Decode(text, 0, cp) == 1 && cp == U'a');
    CHECK(Utf8Decode(text, 1, cp) == 3 && cp == U'中');
    CHECK(Utf8Decode(text, 4, cp) == 1 && cp == U'b');
    CHECK(CodePointWidth(U'中') == 2);
    CHECK(CodePointWidth(U'a') == 1);

    CHECK(Utf8Next(text, 0) == 1);
    CHECK(Utf8Next(text, 1) == 4);
    CHECK(Utf8Prev(text, 4) == 1);
    CHECK(Utf8Prev(text, 1) == 0);
  }

  // Wrapping ----------------------------------------------------------------
  {
    const auto lines = WrapText("一二三四五", 4);
    CHECK(lines.size() == 3);
    CHECK(lines[0] == "一二");
    CHECK(lines[1] == "三四");
    CHECK(lines[2] == "五");

    const auto explicit_lines = WrapText("a\nb", 10);
    CHECK(explicit_lines.size() == 2);
    CHECK(explicit_lines[0] == "a");
    CHECK(explicit_lines[1] == "b");
  }

  // Ellipsizing -------------------------------------------------------------
  {
    CHECK(Ellipsize("hello", 10) == "hello");
    CHECK(Ellipsize("hello world", 8) == "hello w…");
    CHECK(Ellipsize("你好世界", 5) == "你好…");
    CHECK(Ellipsize("abc", 0).empty());
  }

  // URL encoding ------------------------------------------------------------
  {
    CHECK(UrlEncode("a b") == "a%20b");
    CHECK(UrlEncode("a/b?c=d") == "a%2Fb%3Fc%3Dd");
    CHECK(UrlEncode("abc-_.~") == "abc-_.~");
  }

  // Date accuracy -----------------------------------------------------------
  {
    const std::string start = "2026-09-25 12:34:56";
    CHECK(FormatDateByAccuracy(start, "year") == "2026");
    CHECK(FormatDateByAccuracy(start, "month") == "2026-09");
    CHECK(FormatDateByAccuracy(start, "day") == "2026-09-25");
    CHECK(FormatDateByAccuracy(start, "hour") == "2026-09-25 12");
    CHECK(FormatDateByAccuracy(start, "minute") == "2026-09-25 12:34");
    CHECK(FormatDateByAccuracy(start, "second") == start);
    CHECK(FormatDateByAccuracy("2026-09-25T12:34:56", "day") == "2026-09-25");
    CHECK(FormatDateByAccuracy("2026-09-25T12:34:56", "hour") ==
          "2026-09-25 12");
    CHECK(FormatDateByAccuracy("2026", "day") == "2026");
    CHECK(FormatDateByAccuracy("", "day").empty());
    CHECK(FormatDateByAccuracy(start, "unknown") == start);
  }

  // URL normalization -------------------------------------------------------
  {
    CHECK(NormalizeUrl("").has_value() == false);    CHECK(NormalizeUrl("   ").has_value() == false);
    CHECK(NormalizeUrl("sparkorg.dpdns.org").value() ==
          "https://sparkorg.dpdns.org");
    CHECK(NormalizeUrl("  https://example.org/  ").value() ==
          "https://example.org");
    CHECK(NormalizeUrl("http://127.0.0.1:8096/").value() ==
          "http://127.0.0.1:8096");
    CHECK(NormalizeUrl("ftp://example.org").has_value() == false);
    CHECK(NormalizeUrl("https://").has_value() == false);
    CHECK(NormalizeUrl("bad host").has_value() == false);
    CHECK(NormalizeUrl("https://[::1]:8096").value() ==
          "https://[::1]:8096");
  }

  // Instance precedence -----------------------------------------------------
  {
    InstanceConfig instance;
    CHECK(instance.EffectiveMain() == kDefaultMainUrl);
    CHECK(instance.EffectiveStatus() == kDefaultStatusUrl);

    instance.autoMain = "https://auto.example";
    instance.autoStatus = "https://status-auto.example";
    instance.autoForum = "https://forum-auto.example";
    CHECK(instance.EffectiveMain() == "https://auto.example");
    CHECK(instance.EffectiveStatus() == "https://status-auto.example");
    CHECK(instance.EffectiveForum() == "https://forum-auto.example");

    instance.mainOverride = "https://manual.example";
    instance.statusOverride = "https://status-manual.example";
    instance.forumOverride = "https://forum-manual.example";
    CHECK(instance.EffectiveMain() == "https://manual.example");
    CHECK(instance.EffectiveStatus() == "https://status-manual.example");
    CHECK(instance.EffectiveForum() == "https://forum-manual.example");
    CHECK(instance.MainIsManual());
    CHECK(instance.StatusIsManual());
    CHECK(instance.ForumIsManual());
  }

  // Service source parsing --------------------------------------------------
  {
    const auto json = ParseServiceSource(R"({
      "home_domain": "sparkorg.dpdns.org",
      "services": {
        "HOME": "sparkorg.dpdns.org",
        "FORUM": "forum.sparkorg.dpdns.org",
        "STATUS": "status.sparkorg.dpdns.org"
      }
    })");
    CHECK(json.ok);
    CHECK(json.value.home.has_value());
    CHECK(json.value.home.value() == "https://sparkorg.dpdns.org");
    CHECK(json.value.status.has_value());
    CHECK(json.value.status.value() == "https://status.sparkorg.dpdns.org");
    CHECK(json.value.forum.has_value());
    CHECK(json.value.forum.value() == "https://forum.sparkorg.dpdns.org");

    const auto fallback_home = ParseServiceSource(R"({
      "services": {"HOME": "home.example", "FORUM": "forum.example", "STATUS": "status.example"}
    })");
    CHECK(fallback_home.ok);
    CHECK(fallback_home.value.home.value() == "https://home.example");
    CHECK(fallback_home.value.forum.value() == "https://forum.example");

    const auto plain = ParseServiceSource("\n\n  example.org  \nignored\n");
    CHECK(plain.ok);
    CHECK(plain.value.home.has_value());
    CHECK(plain.value.home.value() == "https://example.org");
    CHECK(plain.value.status.has_value() == false);
    CHECK(plain.value.forum.has_value() == false);

    CHECK(ParseServiceSource("").ok == false);
    CHECK(ParseServiceSource("   \n").ok == false);
    CHECK(ParseServiceSource("{\"foo\": 1}").ok == false);
    CHECK(ParseServiceSource("{not json").ok == false);
  }

  // API models --------------------------------------------------------------
  {
    CHECK(FormatDateField({{"date", "2026-09-25"}}) == "2026-09-25");
    CHECK(FormatDateField({{"date", {{"start", "2026-09-25 00:00:00"},
                                     {"accuracy", "day"}}}}) == "2026-09-25");
    CHECK(FormatDateField({{"date", {{"start", "2026-09-25 00:00:00"},
                                     {"accuracy", "month"}}}}) == "2026-09");
    CHECK(FormatDateField(nlohmann::json::object()).empty());
    CHECK(FormatDateField({{"date", 42}}).empty());
  }

  {
    const auto device = nlohmann::json::parse(R"({
      "device_code": "dc", "user_code": "ABCD-EFGH",
      "verification_uri": "https://example/device",
      "verification_uri_complete": "https://example/device?code=ABCD-EFGH",
      "expires_in": 600, "interval": 5, "scopes": []
    })");
    const DeviceCode parsed = ParseDeviceCode(device);
    CHECK(parsed.deviceCode == "dc");
    CHECK(parsed.userCode == "ABCD-EFGH");
    CHECK(parsed.expiresIn == 600);
    CHECK(parsed.interval == 5);
  }

  // TOML config round-trip --------------------------------------------------
  {
    Config cfg;
    cfg.configPath = TempPath("spark-client-test-config.toml");
    cfg.instance.syncUrl = "https://sync.example/services.json";
    cfg.instance.mainOverride = "https://127.0.0.1:8096";
    cfg.instance.statusOverride = "https://status.example";
    cfg.instance.forumOverride = "https://forum.example";
    cfg.instance.autoMain = "https://auto.example";
    cfg.instance.autoStatus = "https://status-auto.example";
    cfg.instance.autoForum = "https://forum-auto.example";
    cfg.language = "en-us";
    cfg.insecure = true;
    cfg.syncOnStart = false;
    cfg.showRawDetails = true;
    cfg.desktopNotifications = false;
    cfg.trayIcon = true;
    cfg.trayNotifications = false;
    cfg.token.plaintext = "spark_test";
    cfg.token.id = "42";
    cfg.token.label = "test";
    cfg.token.username = "jianyin";
    cfg.token.scopes = {"news.edit", "profile.write"};
    cfg.topBar = {{"page:home", true, false},
                  {"page:news", true, true},
                  {"plugin:manage-news:save-news", false, true}};
    cfg.pluginsDisabled = {"manage-forum", "forum"};
    cfg.shortcuts = {{"shortcut:forum:new-topic", "ctrl-n"},
                     {"shortcut:home:refresh", "f5"}};
    cfg.forum.token = "flarum_test";
    cfg.forum.userId = "2";
    cfg.forum.username = "hoewllo";
    cfg.forum.displayName = "Jianyin Li";

    CHECK(cfg.Save());

    const std::string text = ReadFile(cfg.configPath);
    CHECK(text.find("[instance]") != std::string::npos);
    CHECK(text.find("sync_url") != std::string::npos);
    CHECK(text.find("auto_main") != std::string::npos);
    CHECK(text.find("[auth]") != std::string::npos);
    CHECK(text.find("[forum]") != std::string::npos);
    CHECK(text.find("flarum_test") != std::string::npos);

    const Config loaded = Config::Load(cfg.configPath);
    CHECK(loaded.configPath == cfg.configPath);
    CHECK(loaded.instance.syncUrl == cfg.instance.syncUrl);
    CHECK(loaded.instance.mainOverride == cfg.instance.mainOverride);
    CHECK(loaded.instance.statusOverride == cfg.instance.statusOverride);
    CHECK(loaded.instance.forumOverride == cfg.instance.forumOverride);
    CHECK(loaded.instance.autoMain == cfg.instance.autoMain);
    CHECK(loaded.instance.autoStatus == cfg.instance.autoStatus);
    CHECK(loaded.instance.autoForum == cfg.instance.autoForum);
    CHECK(loaded.EffectiveMain() == cfg.instance.mainOverride.value());
    CHECK(loaded.EffectiveForum() == cfg.instance.forumOverride.value());
    CHECK(loaded.language == cfg.language);
    CHECK(loaded.insecure);
    CHECK(loaded.syncOnStart == false);
    CHECK(loaded.showRawDetails);
    CHECK(loaded.desktopNotifications == false);
    CHECK(loaded.trayIcon == true);
    CHECK(loaded.trayNotifications == false);
    CHECK(loaded.token.plaintext == "spark_test");
    CHECK(loaded.token.id == "42");
    CHECK(loaded.token.label == "test");
    CHECK(loaded.token.username == "jianyin");
    CHECK(loaded.token.scopes.size() == 2);
    CHECK(loaded.token.scopes[0] == "news.edit");
    CHECK(loaded.token.scopes[1] == "profile.write");
    CHECK(loaded.topBar.size() == 3);
    CHECK(loaded.topBar[0].id == "page:home");
    CHECK(loaded.topBar[1].id == "page:news");
    CHECK(loaded.topBar[1].collapsed);
    CHECK(loaded.topBar[2].id == "plugin:manage-news:save-news");
    CHECK(!loaded.topBar[2].visible);
    CHECK(loaded.topBar[2].collapsed);
    CHECK(loaded.pluginsDisabled.size() == 2);
    CHECK(loaded.pluginsDisabled[0] == "manage-forum");
    CHECK(loaded.pluginsDisabled[1] == "forum");
    CHECK(loaded.shortcuts.size() == 2);
    CHECK(loaded.shortcuts[0].id == "shortcut:forum:new-topic");
    CHECK(loaded.shortcuts[0].key == "ctrl-n");
    CHECK(loaded.shortcuts[1].key == "f5");
    CHECK(text.find("[plugins]") != std::string::npos);
    CHECK(loaded.forum.token == "flarum_test");
    CHECK(loaded.forum.userId == "2");
    CHECK(loaded.forum.username == "hoewllo");
    CHECK(loaded.forum.displayName == "Jianyin Li");

    std::remove(cfg.configPath.c_str());
  }

  // Concurrent saves merge per field ---------------------------------------
  {
    const std::string path = TempPath("spark-client-merge.toml");
    std::remove(path.c_str());

    Config base;
    base.configPath = path;
    base.instance.syncUrl = "https://sync.example/services.json";
    base.instance.mainOverride = "https://old.example";
    base.token.plaintext = "spark_old";
    base.token.id = "1";
    CHECK(base.Save());

    // Two frontends load the same file, then race to save different fields.
    Config first = Config::Load(path);
    Config second = Config::Load(path);

    first.token.plaintext = "spark_new";
    first.token.id = "2";
    CHECK(first.Save());

    second.instance.mainOverride = "https://new.example";
    CHECK(second.Save());

    const Config merged = Config::Load(path);
    CHECK(merged.token.plaintext == "spark_new");
    CHECK(merged.token.id == "2");
    CHECK(merged.instance.mainOverride == "https://new.example");
    CHECK(merged.instance.syncUrl == "https://sync.example/services.json");

    // Clearing a field still wins when the file has not changed since load.
    Config third = Config::Load(path);
    third.token = {};
    CHECK(third.Save());
    const Config cleared = Config::Load(path);
    CHECK(cleared.token.plaintext.empty());
    CHECK(cleared.instance.mainOverride == "https://new.example");

    std::remove(path.c_str());
  }

  // Top bar preferences -----------------------------------------------------
  {
    const std::vector<TopBarSpec> specs = {
        {"page:home", true, false},
        {"page:news", true, false},
        {"plugin:x:y", false, true},
    };
    const std::vector<TopBarPref> prefs = {
        {"plugin:x:y", true, false},
        {"page:home", false, true},
        {"plugin:gone:old", true, false},
    };
    const auto states = MergeTopBarStates(specs, prefs);
    CHECK(states.size() == 3);
    CHECK(states[0].id == "plugin:x:y");
    CHECK(states[0].visible && !states[0].collapsed);
    CHECK(states[1].id == "page:home");
    CHECK(!states[1].visible && states[1].collapsed);
    CHECK(states[2].id == "page:news");
    CHECK(states[2].visible && !states[2].collapsed);

    const auto round_trip = TopBarPrefsFromStates(states);
    CHECK(round_trip.size() == 3);
    CHECK(round_trip[2].id == "page:news");
  }

  // No legacy config migration ----------------------------------------------
  {
    const std::string missing = TempPath("spark-client-missing.toml");
    const std::string oldJson = TempPath("spark-client-missing.json");
    {
      std::ofstream out(oldJson, std::ios::trunc);
      out << R"({"baseUrl":"https://legacy.example","language":"ja"})";
    }
    const Config fresh = Config::Load(missing);
    CHECK(fresh.configPath == missing);
    CHECK(!fresh.instance.mainOverride.has_value());
    CHECK(fresh.language != "ja");
    CHECK(fresh.token.plaintext.empty());
    std::remove(oldJson.c_str());
  }

  // Detail rendering --------------------------------------------------------
  {
    const auto news = nlohmann::json::parse(R"({
      "slug": "revert-domain",
      "date": {"start": "2026-09-25 00:00:00", "accuracy": "day"},
      "title": "标题",
      "desc": "<p>第一段</p><p>第二段 &amp; 更多</p>",
      "url": "/news#news-revert-domain",
      "priority": -1,
      "active": false,
      "place": {"desc": "北京", "geo": "39.9,116.4"},
      "images": [{"url": "https://example/image.png", "alt": "配图"}]
    })");

    const auto rendered = RenderDetailLines("news", news, 60, false);
    std::string joined;
    for (const auto& line : rendered) joined += line + "\n";
    CHECK(joined.find("日期: 2026-09-25") != std::string::npos);
    CHECK(joined.find("地点: 北京") != std::string::npos);
    CHECK(joined.find("停用") == std::string::npos);
    CHECK(joined.find("正文:") != std::string::npos);
    CHECK(joined.find("第一段") != std::string::npos);
    CHECK(joined.find("第二段 & 更多") != std::string::npos);
    CHECK(joined.find("图片:") != std::string::npos);
    CHECK(joined.find("配图: https://example/image.png") != std::string::npos);
    CHECK(joined.find("原文: /news#news-revert-domain") != std::string::npos);
    CHECK(joined.find("slug") == std::string::npos);
    CHECK(joined.find("priority") == std::string::npos);

    const auto raw = RenderDetailLines("news", news, 60, true);
    std::string raw_joined;
    for (const auto& line : raw) raw_joined += line + "\n";
    CHECK(raw_joined.find("slug: revert-domain") != std::string::npos);
    CHECK(raw_joined.find("priority: -1") != std::string::npos);
  }

  {
    const auto contact = nlohmann::json::parse(R"({
      "slug": "jianyin",
      "name": "Jianyin Li",
      "title": "技术首席",
      "tel": ["+86 000"],
      "email": ["a@example.org"],
      "homepage": [{"name": "主页", "url": "https://example.org"}],
      "pgpFingerprint": "ABCD1234",
      "pgpKey": "-----BEGIN PGP PUBLIC KEY BLOCK-----"
    })");

    const auto rendered = RenderDetailLines("contact", contact, 60, false);
    std::string joined;
    for (const auto& line : rendered) joined += line + "\n";
    CHECK(joined.find("姓名: Jianyin Li") != std::string::npos);
    CHECK(joined.find("职务: 技术首席") != std::string::npos);
    CHECK(joined.find("电话:") != std::string::npos);
    CHECK(joined.find("邮箱:") != std::string::npos);
    CHECK(joined.find("- 主页: https://example.org") != std::string::npos);
    CHECK(joined.find("PGP 指纹: ABCD1234") != std::string::npos);
    CHECK(joined.find("PGP 公钥: 已省略") != std::string::npos);
    CHECK(joined.find("BEGIN PGP") == std::string::npos);
  }

  {
    const auto platform = nlohmann::json::parse(R"({
      "slug": "forum",
      "name": "论坛",
      "desc": "社区交流",
      "button": "进入",
      "url": "https://forum.example",
      "pageUrl": "/platform#platform-forum",
      "priority": 1
    })");

    const auto rendered = RenderDetailLines("platform", platform, 60, false);
    std::string joined;
    for (const auto& line : rendered) joined += line + "\n";
    CHECK(joined.find("名称: 论坛") != std::string::npos);
    CHECK(joined.find("简介:") != std::string::npos);
    CHECK(joined.find("按钮: 进入") != std::string::npos);
    CHECK(joined.find("地址: https://forum.example") != std::string::npos);
    CHECK(joined.find("站内页: /platform#platform-forum") !=
          std::string::npos);
  }

  {
    const auto me = nlohmann::json::parse(R"({
      "self": true,
      "user": {
        "username": "jianyin",
        "fullName": "Jianyin Li",
        "role": "admin",
        "lastSeenAt": "2026-11-11 00:00:00",
        "avatar": null,
        "displayEmail": "a@example.org",
        "emails": ["a@example.org"],
        "pgpFingerprint": "ABCD1234",
        "pgpAlgorithm": "Ed25519",
        "pgpPublicKey": "-----BEGIN PGP PUBLIC KEY BLOCK-----",
        "pgpRevoked": false
      }
    })");

    const auto rendered = RenderMeLines(me, 60, false);
    std::string joined;
    for (const auto& line : rendered) joined += line + "\n";
    CHECK(joined.find("用户名: jianyin") != std::string::npos);
    CHECK(joined.find("显示名: Jianyin Li") != std::string::npos);
    CHECK(joined.find("角色: admin") != std::string::npos);
    CHECK(joined.find("头像: 无") != std::string::npos);
    CHECK(joined.find("PGP 指纹: ABCD1234") != std::string::npos);
    CHECK(joined.find("PGP 公钥: 已省略") != std::string::npos);
    CHECK(joined.find("BEGIN PGP") == std::string::npos);

    const auto raw = RenderMeLines(me, 60, true);
    std::string raw_joined;
    for (const auto& line : raw) raw_joined += line + "\n";
    CHECK(raw_joined.find("pgpPublicKey") != std::string::npos);

    // The live /me.json uses display_name; fullName remains supported.
    const auto snake = nlohmann::json::parse(R"({
      "user": {"username": "admin", "display_name": "测试"}
    })");
    const auto snake_rendered = RenderMeLines(snake, 60, false);
    std::string snake_joined;
    for (const auto& line : snake_rendered) snake_joined += line + "\n";
    CHECK(snake_joined.find("显示名: 测试") != std::string::npos);
  }

  // HTML stripping ----------------------------------------------------------
  {
    CHECK(StripHtml("a<br>b") == "a\nb");
    CHECK(StripHtml("<p>Hello &amp; <b>world</b></p><p>Second</p>") ==
          "Hello & world\n\nSecond");
    CHECK(StripHtml("&lt;tag&gt; &quot;x&quot; &#39;y&#39;") ==
          "<tag> \"x\" 'y'");
  }

  // Markdown toolbar helper ------------------------------------------------
  {
    using spark::ApplyMarkdownAction;
    using spark::MarkdownAction;
    using spark::MarkdownWordAt;

    const auto bold = ApplyMarkdownAction("hello world", 0, 5,
                                          MarkdownAction::Bold);
    CHECK(bold.text == "**hello** world");
    CHECK(bold.selectionStart == 2 && bold.selectionEnd == 7);
    const auto unbold =
        ApplyMarkdownAction(bold.text, bold.selectionStart, bold.selectionEnd,
                            MarkdownAction::Bold);
    CHECK(unbold.text == "hello world");
    CHECK(unbold.selectionStart == 0 && unbold.selectionEnd == 5);

    const auto empty_bold =
        ApplyMarkdownAction("ab", 1, 1, MarkdownAction::Bold);
    CHECK(empty_bold.text == "a****b");
    CHECK(empty_bold.selectionStart == 3 && empty_bold.selectionEnd == 3);

    const auto link = ApplyMarkdownAction("hi", 0, 2, MarkdownAction::Link);
    CHECK(link.text == "[hi](https://)");
    CHECK(link.selectionStart == 5 && link.selectionEnd == 13);

    const auto heading =
        ApplyMarkdownAction("title\nbody", 0, 0, MarkdownAction::Heading);
    CHECK(heading.text == "## title\nbody");
    const auto unheading = ApplyMarkdownAction(
        heading.text, heading.selectionStart, heading.selectionEnd,
        MarkdownAction::Heading);
    CHECK(unheading.text == "title\nbody");

    const auto bullet =
        ApplyMarkdownAction("one\ntwo", 0, 7, MarkdownAction::Bullet);
    CHECK(bullet.text == "- one\n- two");
    const auto unbullet = ApplyMarkdownAction(
        bullet.text, bullet.selectionStart, bullet.selectionEnd,
        MarkdownAction::Bullet);
    CHECK(unbullet.text == "one\ntwo");

    const auto numbered =
        ApplyMarkdownAction("one\ntwo", 0, 7, MarkdownAction::Numbered);
    CHECK(numbered.text == "1. one\n2. two");
    const auto unnumbered = ApplyMarkdownAction(
        numbered.text, numbered.selectionStart, numbered.selectionEnd,
        MarkdownAction::Numbered);
    CHECK(unnumbered.text == "one\ntwo");

    const auto quote =
        ApplyMarkdownAction("one\ntwo", 0, 7, MarkdownAction::Quote);
    CHECK(quote.text == "> one\n> two");

    const auto inline_code =
        ApplyMarkdownAction("abc", 0, 3, MarkdownAction::Code);
    CHECK(inline_code.text == "`abc`");
    const auto fence =
        ApplyMarkdownAction("a\nb", 0, 3, MarkdownAction::Code);
    CHECK(fence.text == "```\na\nb\n```");

    CHECK((MarkdownWordAt("hello world", 2) ==
           std::make_pair<std::size_t, std::size_t>(0, 5)));
    CHECK((MarkdownWordAt("hi there", 2) ==
           std::make_pair<std::size_t, std::size_t>(2, 2)));
    CHECK((MarkdownWordAt("你好 world", 3) ==
           std::make_pair<std::size_t, std::size_t>(0, 6)));

    MarkdownAction parsed = MarkdownAction::Bold;
    CHECK(spark::ParseMarkdownAction("code", parsed) &&
          parsed == MarkdownAction::Code);
    CHECK(!spark::ParseMarkdownAction("nope", parsed));
  }

  // UnifiedPush payloads ----------------------------------------------------
  {
    CHECK(SafePushLink(" https://spark.example/a ") ==
          "https://spark.example/a");
    CHECK(SafePushLink("http://spark.example/b") ==
          "http://spark.example/b");
    CHECK(SafePushLink("javascript:alert(1)").empty());
    CHECK(SafePushLink("file:///etc/passwd").empty());
    CHECK(SafePushLink("").empty());

    CHECK(NormalizePushLevel("success") == "success");
    CHECK(NormalizePushLevel(" WARN ") == "warn");
    CHECK(NormalizePushLevel("danger") == "danger");
    CHECK(NormalizePushLevel("weird") == "info");

    std::vector<std::string> seen;
    std::string id = "one";
    CHECK(RememberPushMessage(id, seen));
    CHECK(!RememberPushMessage(id, seen));
    id = "two";
    CHECK(RememberPushMessage(id, seen));
    id = "three";
    CHECK(RememberPushMessage(id, seen));
    id = "four";
    CHECK(RememberPushMessage(id, seen, 3));
    CHECK(seen.size() == 3);
    CHECK(seen.front() == "two");
    CHECK(seen.back() == "four");
    id.clear();
    CHECK(!RememberPushMessage(id, seen));

    const std::string notice_raw = R"({"event":"notice.publish",)"
        R"("notice":{"id":42,"titleI18n":{"zh-cn":"标题","en-us":"Title"},)"
        R"("bodyI18n":{"zh-cn":"内容","en-us":"Body"},"level":"warn",)"
        R"("link":"https://spark.example/n/42"},"sentAt":"2026-12-24T01:02:03Z"})";
    const auto notice_zh = ParsePushPayload(notice_raw, "zh-cn");
    CHECK(notice_zh.has_value());
    if (notice_zh) {
      CHECK(notice_zh->id == "n42");
      CHECK(notice_zh->event == "notice.publish");
      CHECK(notice_zh->title == "标题");
      CHECK(notice_zh->body == "内容");
      CHECK(notice_zh->level == "warn");
      CHECK(notice_zh->link == "https://spark.example/n/42");
      CHECK(notice_zh->sentAt == "2026-12-24T01:02:03Z");
      CHECK(!notice_zh->approval.has_value());
      CHECK(PushNoticeItemId(*notice_zh) == "notice:42");
    }
    const auto notice_en = ParsePushPayload(notice_raw, "en-us");
    CHECK(notice_en.has_value() && notice_en->title == "Title");

    const std::string approval_raw =
        R"({"event":"approval.request",)"
        R"("sentAt":"2026-12-24T01:02:03Z","approval":{"id":7,)"
        R"("kind":"login","detail":"Browser sign-in","ip":"203.0.113.9",)"
        R"("userAgent":"Firefox/140","expiresIn":120,)"
        R"("createdAt":"2026-12-24T01:01:00Z"}})";
    const auto approval = ParsePushPayload(approval_raw, "zh-cn");
    CHECK(approval.has_value());
    if (approval) {
      CHECK(approval->event == "approval.request");
      CHECK(approval->approval.has_value());
      if (approval->approval) {
        CHECK(approval->approval->id == 7);
        CHECK(approval->approval->IsLogin());
        CHECK(approval->approval->detail == "Browser sign-in");
        CHECK(approval->approval->ip == "203.0.113.9");
        CHECK(approval->approval->userAgent == "Firefox/140");
        CHECK(approval->approval->expiresIn == 120);
      }
      CHECK(PushNoticeItemId(*approval).empty());
    }
    CHECK(!ParsePushPayload(
               R"({"event":"approval.request","approval":{"id":0,)"
               R"("detail":"x","expiresIn":30}})",
               "en-us")
               .has_value());
    CHECK(!ParsePushPayload(
               R"({"event":"approval.request","approval":{"id":1,)"
               R"("detail":"x","expiresIn":0}})",
               "en-us")
               .has_value());
    CHECK(!ParsePushPayload(
               R"({"event":"approval.request","approval":{"id":1,)"
               R"("detail":"","ip":"","expiresIn":30}})",
               "en-us")
               .has_value());

    const auto ntfy = ParsePushPayload(
        R"({"title":"Test push","message":"Hello","level":"danger",)"
        R"("click":"https://spark.example/x"})",
        "en-us");
    CHECK(ntfy.has_value());
    if (ntfy) {
      CHECK(ntfy->event == "notice.publish");
      CHECK(ntfy->title == "Test push");
      CHECK(ntfy->body == "Hello");
      CHECK(ntfy->level == "danger");
      CHECK(ntfy->link == "https://spark.example/x");
    }

    const auto plain = ParsePushPayload("plain distributor test", "en-us");
    CHECK(plain.has_value());
    if (plain) {
      CHECK(plain->event == "text");
      CHECK(plain->title == "Spark ORG");
      CHECK(plain->body == "plain distributor test");
    }
    CHECK(!ParsePushPayload("   ", "en-us").has_value());

    // Descriptor JSON shared by the relay, click helper and frontends.
    if (notice_zh) {
      const std::string descriptor = PushPayloadToJson(*notice_zh);
      const nlohmann::json parsed = nlohmann::json::parse(descriptor);
      CHECK(parsed.value("type", std::string{}) == "notice");
      const auto round = PushPayloadFromJson(descriptor);
      CHECK(round.has_value());
      if (round) {
        CHECK(round->id == notice_zh->id);
        CHECK(round->title == notice_zh->title);
        CHECK(round->body == notice_zh->body);
        CHECK(round->level == notice_zh->level);
        CHECK(round->link == notice_zh->link);
        CHECK(!round->approval.has_value());
      }
    }
    if (approval) {
      const std::string descriptor = PushPayloadToJson(*approval);
      const nlohmann::json parsed = nlohmann::json::parse(descriptor);
      CHECK(parsed.value("type", std::string{}) == "approval");
      const auto round = PushPayloadFromJson(descriptor);
      CHECK(round.has_value());
      if (round && round->approval) {
        CHECK(round->approval->id == 7);
        CHECK(round->approval->kind == "login");
        CHECK(round->approval->detail == "Browser sign-in");
        CHECK(round->approval->ip == "203.0.113.9");
        CHECK(round->approval->expiresIn == 120);
      } else {
        CHECK(false);
      }
    }
    CHECK(!PushPayloadFromJson("not json").has_value());

    {
      PushPayload forum;
      forum.event = "forum.flag";
      forum.id = "n321";
      CHECK(PushNoticeItemId(forum) == "notice:321");
      forum.id = "42";
      CHECK(PushNoticeItemId(forum) == "notice:42");
      forum.id = "h0123456789abcdef";
      CHECK(PushNoticeItemId(forum).empty());
      forum.id = "not-a-notice";
      CHECK(PushNoticeItemId(forum).empty());
    }

    CHECK(NormalizePushApprovalCode(" ab ") == "AB");
    CHECK(NormalizePushApprovalCode("0f") == "0F");
    CHECK(NormalizePushApprovalCode("\t9A\n") == "9A");
    CHECK(NormalizePushApprovalCode("a").empty());
    CHECK(NormalizePushApprovalCode("abc").empty());
    CHECK(NormalizePushApprovalCode("zz").empty());
  }

  // UnifiedPush config + distributor helpers --------------------------------
  {
    const std::string path = TempPath("spark-client-push.toml");
    std::remove(path.c_str());
    Config cfg;
    cfg.configPath = path;
    cfg.push.enabled = true;
    cfg.push.prompted = true;
    cfg.push.distributor = "org.unifiedpush.Distributor.ntfy";
    cfg.push.token = "11111111-2222-4333-8444-555555555555";
    cfg.push.endpoint = "https://push.example/endpoint";
    cfg.push.hookId = 12;
    cfg.push.hookEndpoint = "https://hook.example/old";
    cfg.push.oldEndpoints = {"https://hook.example/older"};
    cfg.push.hookSecret = "secret";
    cfg.push.lastError = "network_error";
    cfg.push.lastMessageAt = 1766538000;
    cfg.push.seenIds = {"n1", "n2"};
    CHECK(cfg.Save());
    const std::string text = ReadFile(path);
    CHECK(text.find("[push]") != std::string::npos);
    CHECK(text.find("org.unifiedpush.Distributor.ntfy") != std::string::npos);
    const Config loaded = Config::Load(path);
    CHECK(loaded.push.enabled);
    CHECK(loaded.push.prompted);
    CHECK(loaded.push.distributor == cfg.push.distributor);
    CHECK(loaded.push.token == cfg.push.token);
    CHECK(loaded.push.endpoint == cfg.push.endpoint);
    CHECK(loaded.push.hookId == 12);
    CHECK(loaded.push.hookEndpoint == "https://hook.example/old");
    CHECK(loaded.push.oldEndpoints.size() == 1);
    CHECK(loaded.push.oldEndpoints[0] == "https://hook.example/older");
    CHECK(loaded.push.hookSecret == "secret");
    CHECK(loaded.push.lastError == "network_error");
    CHECK(loaded.push.lastMessageAt == 1766538000);
    CHECK(loaded.push.seenIds.size() == 2);
    CHECK(loaded.push.seenIds[1] == "n2");

    // Concurrent edits to different push fields merge instead of clobbering.
    Config first = Config::Load(path);
    Config second = Config::Load(path);
    first.push.lastError = "action_required";
    CHECK(first.Save());
    second.push.endpoint = "https://push.example/new";
    CHECK(second.Save());
    const Config merged = Config::Load(path);
    CHECK(merged.push.lastError == "action_required");
    CHECK(merged.push.endpoint == "https://push.example/new");
    CHECK(merged.push.distributor == cfg.push.distributor);
    std::remove(path.c_str());

    const std::string token = NewUnifiedPushToken();
    CHECK(token.size() == 36);
    CHECK(token[8] == '-' && token[13] == '-' && token[18] == '-' &&
          token[23] == '-');
    CHECK(token[14] == '4');
    CHECK(token.find_first_not_of("0123456789abcdef-") == std::string::npos);
    CHECK(NewUnifiedPushToken() != token);
    CHECK(UnifiedPushDistributorLabel("org.unifiedpush.Distributor.ntfy") ==
          "ntfy");
    CHECK(UnifiedPushDistributorLabel("plain") == "plain");
  }

  // i18n catalogs / Weblate .po loading ------------------------------------
  {
    const std::string dir = TempPath("spark-client-i18n-locale");
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    {
      std::ofstream out(dir + "/xx.po");
      out << "msgid \"\"\n"
             "msgstr \"\"\n"
             "\"Language: xx\\n\"\n"
             "\"Content-Type: text/plain; charset=UTF-8\\n\"\n"
             "\n"
             "msgid \"English\"\n"
             "msgstr \"译文\"\n"
             "\n"
             "#, fuzzy\n"
             "msgid \"Fuzzy\"\n"
             "msgstr \"模糊\"\n"
             "\n"
             "msgid \"Multi\\nline\"\n"
             "msgstr \"多行\"\n";
    }
    {
      std::ofstream out(dir + "/zh_Hans.po");
      out << "msgid \"\"\n"
             "msgstr \"\"\n"
             "\"Language: zh_Hans\\n\"\n"
             "\"Content-Type: text/plain; charset=UTF-8\\n\"\n"
             "\n"
             "msgid \"English\"\n"
             "msgstr \"中文翻译\"\n"
             "\n"
             "msgid \"Multi\\nline\"\n"
             "msgstr \"多行\"\n";
    }
    SetEnvVar("SPARK_LOCALE_DIR", dir);
    ClearTranslationCache();
    CHECK(Tr("中文", "English", "xx") == "译文");
    CHECK(Tr("中文", "English", "xx-YY") == "译文");
    CHECK(Tr("中文", "English", "en-us") == "English");
    CHECK(Tr("中文", "English", "yy") == "English");
    CHECK(Tr("中文", "English", "zh-cn") == "中文翻译");
    CHECK(Tr("中文", "English", "zh-tw") == "中文翻译");
    CHECK(Tr("中文", "Multi\nline", "zh-cn") == "多行");
    CHECK(Tr("中文", "Fuzzy", "xx") == "Fuzzy");
    CHECK(LanguageDisplayName("zh-cn", "en-us") == "中文");
    CHECK(LanguageDisplayName("zh-tw", "en-us") == "繁體中文");
    CHECK(LanguageDisplayName("de", "en-us") == "Deutsch");
    CHECK(LanguageDisplayName("system", "zh-cn") == "跟随系统");
    CHECK(LanguageDisplayName("system", "en-us") == "System");
    CHECK(ResolveLanguageTag("de-ch", {"de", "en-us"}, "en-us") == "de");
    CHECK(ResolveLanguageTag("zh-hans", {"zh-cn", "en-us"}, "en-us") ==
          "zh-cn");
    SetTranslationLanguage("xx");
    CHECK(Tr("中文", "English") == "译文");
    SetTranslationLanguage("zh-cn");
    ClearTranslationCache();
    SetEnvVar("SPARK_LOCALE_DIR", "");
    std::filesystem::remove_all(dir);
  }

  if (g_failures != 0) {
    std::fprintf(stderr, "%d test(s) failed\n", g_failures);
    return EXIT_FAILURE;
  }
  CHECK(spark::NormalizeShortcutKey("Ctrl+N") == "ctrl-n");
  CHECK(spark::NormalizeShortcutKey("ctrl+n") == "ctrl-n");
  CHECK(spark::NormalizeShortcutKey("F12") == "f12");
  CHECK(spark::NormalizeShortcutKey("ctrl-1") == std::nullopt);
  CHECK(spark::NormalizeShortcutKey("f13") == std::nullopt);
  CHECK(spark::NormalizeShortcutKey("") == std::nullopt);
  {
    const std::vector<spark::ShortcutBinding> bindings = {
        {"shortcut:a:x", "ctrl-n"}};
    CHECK(spark::ShortcutKeyTaken(bindings, "ctrl-n", "shortcut:b:y"));
    CHECK(!spark::ShortcutKeyTaken(bindings, "ctrl-n", "shortcut:a:x"));
  }

  std::printf("all tests passed\n");
  return EXIT_SUCCESS;
}
