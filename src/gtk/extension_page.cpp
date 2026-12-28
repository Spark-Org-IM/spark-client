#include <set>
#include "gtk/extension_page.h"

#include <gdk/gdkkeysyms.h>

#include <string>
#include <utility>
#include <vector>

#include "gtk/async.h"
#include "gtk/widgets.h"
#include "markdown.h"
#include "util.h"

namespace spark::gtk {
namespace {

constexpr int kViewWidth = 96;

const nlohmann::json& ArrayField(const nlohmann::json& doc,
                                 const char* key) {
  static const nlohmann::json kEmpty = nlohmann::json::array();
  if (!doc.is_object() || !doc.contains(key)) return kEmpty;
  const nlohmann::json& value = doc.at(key);
  return value.is_array() ? value : kEmpty;
}

std::string LocalizedLabel(const nlohmann::json& label,
                           const std::string& lang) {
  if (label.is_string()) return label.get<std::string>();
  if (!label.is_object() || label.empty()) return {};
  const std::string tag = ToLower(Trim(lang));
  const std::string base = tag.substr(0, tag.find('-'));
  for (const std::string& key : {tag, base}) {
    if (!key.empty() && label.contains(key) && label.at(key).is_string()) {
      return label.at(key).get<std::string>();
    }
  }
  for (const auto& [key, value] : label.items()) {
    (void)key;
    if (value.is_string()) return value.get<std::string>();
  }
  return {};
}

std::vector<nlohmann::json> FormsOf(const nlohmann::json& view) {
  std::vector<nlohmann::json> forms;
  if (!view.is_object()) return forms;
  if (view.contains("forms") && view.at("forms").is_array()) {
    for (const auto& form : view.at("forms")) {
      if (form.is_object()) forms.push_back(form);
    }
  }
  if (forms.empty() && view.contains("form") && view.at("form").is_object()) {
    forms.push_back(view.at("form"));
  }
  return forms;
}

void ClearBox(GtkWidget* box) {
  GtkWidget* child = gtk_widget_get_first_child(box);
  while (child != nullptr) {
    GtkWidget* next = gtk_widget_get_next_sibling(child);
    gtk_box_remove(GTK_BOX(box), child);
    child = next;
  }
}

// Applies a Markdown toolbar action to the selection (or caret) of a
// GtkTextView. GtkTextIter offsets are Unicode characters while the shared
// helper works on UTF-8 bytes, so convert both ways.
void ApplyMarkdownToTextView(GtkTextView* view, MarkdownAction action) {
  if (!GTK_IS_TEXT_VIEW(view)) return;
  GtkTextBuffer* buffer = gtk_text_view_get_buffer(view);
  GtkTextIter start{};
  GtkTextIter end{};
  gtk_text_buffer_get_bounds(buffer, &start, &end);
  gchar* raw = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
  std::string text = raw == nullptr ? std::string{} : std::string(raw);
  g_free(raw);

  GtkTextIter sel_start{};
  GtkTextIter sel_end{};
  if (!gtk_text_buffer_get_selection_bounds(buffer, &sel_start, &sel_end)) {
    gtk_text_buffer_get_iter_at_mark(buffer, &sel_start,
                                     gtk_text_buffer_get_insert(buffer));
    sel_end = sel_start;
  }
  const int char_start = gtk_text_iter_get_offset(&sel_start);
  const int char_end = gtk_text_iter_get_offset(&sel_end);
  const auto char_to_byte = [&text](int chars) -> std::size_t {
    const glong bytes =
        g_utf8_offset_to_pointer(text.c_str(), chars) - text.c_str();
    return static_cast<std::size_t>(bytes < 0 ? 0 : bytes);
  };
  const MarkdownResult result =
      ApplyMarkdownAction(text, char_to_byte(char_start),
                          char_to_byte(char_end), action);
  const auto byte_to_char = [&result](std::size_t offset) -> int {
    const std::size_t clamped = std::min(offset, result.text.size());
    const gchar* base = result.text.c_str();
    return static_cast<int>(
        g_utf8_pointer_to_offset(base, base + clamped));
  };
  gtk_text_buffer_set_text(buffer, result.text.c_str(),
                           static_cast<gint>(result.text.size()));
  GtkTextIter new_start{};
  GtkTextIter new_end{};
  gtk_text_buffer_get_iter_at_offset(buffer, &new_start,
                                     byte_to_char(result.selectionStart));
  gtk_text_buffer_get_iter_at_offset(buffer, &new_end,
                                     byte_to_char(result.selectionEnd));
  gtk_text_buffer_select_range(buffer, &new_start, &new_end);
  gtk_text_view_scroll_to_iter(view, &new_end, 0.0, FALSE, 0.0, 0.0);
  gtk_widget_grab_focus(GTK_WIDGET(view));
}

void OnMarkdownButton(GtkButton* button, gpointer) {
  GtkWidget* view = GTK_WIDGET(
      g_object_get_data(G_OBJECT(button), "spark-markdown-view"));
  if (view == nullptr) return;
  const int action = GPOINTER_TO_INT(
      g_object_get_data(G_OBJECT(button), "spark-markdown-action"));
  ApplyMarkdownToTextView(GTK_TEXT_VIEW(view),
                          static_cast<MarkdownAction>(action));
}

}  // namespace

ExtensionPage::ExtensionPage(PageContext ctx, PluginPage page)
    : ctx_(std::move(ctx)),
      plugin_id_(std::move(page.pluginId)),
      id_(std::move(page.id)),
      icon_(page.icon.empty() ? "application-x-addon-symbolic" : page.icon) {
  title_ = LocalizedLabel(page.title, ctx_.lang);
  if (title_.empty()) title_ = id_;
}

GtkWidget* ExtensionPage::Widget() {
  if (root_ == nullptr) Build();
  return root_;
}

void ExtensionPage::Build() {
  root_ = gtk_stack_new();
  gtk_stack_set_transition_type(GTK_STACK(root_),
                                GTK_STACK_TRANSITION_TYPE_CROSSFADE);
  GtkEventController* keys = gtk_event_controller_key_new();
  g_signal_connect(keys, "key-pressed",
                   G_CALLBACK(&ExtensionPage::OnKeyPressed), this);
  gtk_widget_add_controller(root_, keys);

  status_ = MakeStatusPage(icon_.c_str(), title_,
                           T(ctx_, "加载中…", "Loading…"));
  gtk_stack_add_named(GTK_STACK(root_), status_, "status");

  content_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_top(content_, 18);
  gtk_widget_set_margin_bottom(content_, 24);
  gtk_widget_set_margin_start(content_, 18);
  gtk_widget_set_margin_end(content_, 18);
  gtk_stack_add_named(GTK_STACK(root_), MakeScrolled(MakeClamp(content_)),
                      "content");
  gtk_stack_set_visible_child_name(GTK_STACK(root_), "status");
}

void ExtensionPage::OnShown() {
  if (!loaded_ && !loading_) Load({}, {});
}

void ExtensionPage::Refresh() { Load(item_, {}); }

void ExtensionPage::Load(const std::string& item, const std::string& next) {
  // A newer request supersedes the one on the wire: on a slow link the user
  // can click another row while the first reply is still pending, and the
  // generation counter discards the stale reply.
  const int generation = ++generation_;
  loading_ = true;

  nlohmann::json params = {{"page", id_}, {"width", kViewWidth}};
  if (!item.empty()) params["item"] = item;
  if (!next.empty()) params["next"] = next;
  if (!query_.empty()) params["q"] = query_;

  const bool append = !next.empty() && view_.is_object() &&
                      view_.value("type", std::string{}) == "list";
  const std::string pluginId = plugin_id_;

  ctx_.worker->Submit([this, generation, params, pluginId, append, item,
                       next] {
    nlohmann::json view;
    ctx_.plugins->View(pluginId, params, view);
    PostToMainThread([this, generation, view, append, item, next] {
      if (generation != generation_) return;
      loading_ = false;
      loaded_ = true;
      next_ = next;

      const std::string type =
          view.is_object() ? view.value("type", std::string{}) : std::string{};
      if (type == "error") {
        const std::string message =
            view.value("message", T(ctx_, "未知错误", "Unknown error"));
        GtkWidget* retry =
            MakePillButton(T(ctx_, "重试", "Retry"), "view-refresh-symbolic",
                           G_CALLBACK(&ExtensionPage::OnRetry), this);
        ShowStatus("dialog-warning-symbolic",
                   T(ctx_, "扩展出错", "Extension error"), message, retry);
        return;
      }

      if (append && type == "list" && view_.is_object() &&
          view_["items"].is_array()) {
        nlohmann::json items = ArrayField(view_, "items");
        std::set<std::string> seen;
        for (const auto& entry : items) {
          const std::string id =
              entry.is_object() ? entry.value("id", std::string{}) : "";
          if (!id.empty()) seen.insert(id);
        }
        for (const auto& entry : ArrayField(view, "items")) {
          const std::string id =
              entry.is_object() ? entry.value("id", std::string{}) : "";
          if (!id.empty() && !seen.insert(id).second) continue;
          items.push_back(entry);
        }
        nlohmann::json merged = view;
        merged["items"] = std::move(items);
        view_ = std::move(merged);
        RenderList();
        return;
      }

      view_ = view;
      item_ = item;
      RenderView();
    });
  });
}

void ExtensionPage::RenderView() {
  ClearBox(content_);
  form_busy_ = false;
  submit_button_ = nullptr;
  const std::string type =
      view_.is_object() ? view_.value("type", std::string{}) : std::string{};
  if (type == "list") {
    RenderList();
  } else if (type == "detail") {
    RenderDetail();
  } else if (type == "text") {
    RenderText();
  } else if (view_.is_object() && view_.contains("form")) {
    form_ = view_.at("form");
    RenderForm();
  } else {
    ShowStatus("dialog-warning-symbolic",
               T(ctx_, "没有可显示的视图", "Nothing to show"),
               T(ctx_, "扩展没有返回页面内容。",
                  "The extension returned no content."));
  }
}

void ExtensionPage::RenderList() {
  const auto& items = ArrayField(view_, "items");

  GtkWidget* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget* heading =
      MakeLabel(view_.value("title", title_), "title-1", false);
  gtk_widget_set_hexpand(heading, TRUE);
  gtk_box_append(GTK_BOX(header), heading);
  GtkWidget* refresh =
      MakeToolbarButton("view-refresh-symbolic",
                        T(ctx_, "刷新", "Refresh").c_str());
  g_signal_connect(refresh, "clicked", G_CALLBACK(&ExtensionPage::OnRetry),
                   this);
  gtk_box_append(GTK_BOX(header), refresh);
  gtk_box_append(GTK_BOX(content_), header);

  if (view_.is_object() && view_.contains("input") &&
      view_.at("input").is_object()) {
    const nlohmann::json& input = view_.at("input");
    std::string label = T(ctx_, "搜索", "Search");
    if (input.contains("label")) {
      const std::string localized = LocalizedLabel(input.at("label"), ctx_.lang);
      if (!localized.empty()) label = localized;
    }
    GtkWidget* entry = gtk_search_entry_new();
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(entry),
                                          label.c_str());
    gtk_editable_set_text(GTK_EDITABLE(entry), query_.c_str());
    g_signal_connect(entry, "activate", G_CALLBACK(&ExtensionPage::OnSearch),
                     this);
    gtk_box_append(GTK_BOX(content_), entry);
  }

  if (items.empty()) {
    gtk_box_append(GTK_BOX(content_),
                   MakeDimLabel(T(ctx_, "暂无内容", "Nothing here yet"), false));
  } else {
    GtkWidget* list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(list), TRUE);
    gtk_widget_add_css_class(list, "boxed-list");
    for (int i = 0; i < static_cast<int>(items.size()); ++i) {
      const nlohmann::json& entry = items[static_cast<std::size_t>(i)];
      std::string subtitle = entry.value("subtitle", std::string{});
      const std::string badge = entry.value("badge", std::string{});
      if (!badge.empty()) {
        if (!subtitle.empty()) subtitle += " · ";
        subtitle += badge;
      }
      GtkWidget* row = MakeActionRow(entry.value("title", std::string{}),
                                     subtitle, icon_.c_str());
      g_object_set_data(G_OBJECT(row), "index",
                        GINT_TO_POINTER(static_cast<int>(i)));
      g_signal_connect(row, "activated",
                       G_CALLBACK(&ExtensionPage::OnRowActivated), this);
      gtk_list_box_append(GTK_LIST_BOX(list), row);
    }
    gtk_box_append(GTK_BOX(content_), list);
  }

  if (!view_.value("next", std::string{}).empty()) {
    GtkWidget* more = MakePillButton(T(ctx_, "加载更多", "Load more"),
                                     "go-down-symbolic",
                                     G_CALLBACK(&ExtensionPage::OnLoadMore),
                                     this);
    gtk_widget_set_halign(more, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(content_), more);
  }

  const std::string pgp_key =
      view_.is_object() ? view_.value("pgp_key", std::string{})
                        : std::string{};
  if (!pgp_key.empty()) {
    GtkWidget* import =
        MakePillButton(T(ctx_, "导入 PGP 公钥", "Import PGP key"),
                       "dialog-password-symbolic",
                       G_CALLBACK(&ExtensionPage::OnImportPgp), this);
    gtk_widget_set_halign(import, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(content_), import);
  }

  const std::vector<nlohmann::json> forms = FormsOf(view_);
  for (std::size_t i = 0; i < forms.size(); ++i) {
    GtkWidget* compose = MakePillButton(
        forms[i].value("title", T(ctx_, "新建", "New")), "list-add-symbolic",
        G_CALLBACK(&ExtensionPage::OnFormButton), this);
    g_object_set_data(G_OBJECT(compose), "spark-form-index",
                      GINT_TO_POINTER(static_cast<int>(i)));
    gtk_widget_set_halign(compose, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(content_), compose);
  }

  gtk_stack_set_visible_child_name(GTK_STACK(root_), "content");
}

void ExtensionPage::RenderDetail() {
  GtkWidget* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget* back =
      MakeToolbarButton("go-previous-symbolic",
                        T(ctx_, "返回", "Back").c_str());
  g_signal_connect(back, "clicked", G_CALLBACK(&ExtensionPage::OnBack), this);
  gtk_box_append(GTK_BOX(header), back);
  GtkWidget* heading =
      MakeLabel(view_.value("title", title_), "title-1", true);
  gtk_widget_set_hexpand(heading, TRUE);
  gtk_box_append(GTK_BOX(header), heading);
  GtkWidget* refresh =
      MakeToolbarButton("view-refresh-symbolic",
                        T(ctx_, "刷新", "Refresh").c_str());
  g_signal_connect(refresh, "clicked", G_CALLBACK(&ExtensionPage::OnRetry),
                   this);
  gtk_box_append(GTK_BOX(header), refresh);
  gtk_box_append(GTK_BOX(content_), header);

  const auto& meta = ArrayField(view_, "meta");
  if (!meta.empty()) {
    GtkWidget* fields = MakeFieldList();
    for (const auto& entry : meta) {
      if (!entry.is_object()) continue;
      const std::string value = entry.value("value", std::string{});
      if (value.empty()) continue;
      AddField(fields, entry.value("label", std::string{}), value);
    }
    gtk_box_append(GTK_BOX(content_), fields);
  }

  const auto& tags = ArrayField(view_, "tags");
  if (!tags.empty()) {
    std::string line;
    for (const auto& tag : tags) {
      if (!tag.is_string()) continue;
      if (!line.empty()) line += "  ";
      line += "#" + tag.get<std::string>();
    }
    gtk_box_append(GTK_BOX(content_), MakeDimLabel(line, true));
  }

  // A one-time secret (TOTP key, recovery codes, a new token) never enters
  // meta/body: the extension puts it in `secret_text`, the user copies it
  // here, and it is gone as soon as the view is left. Never log this.
  const std::string secret =
      view_.is_object() ? view_.value("secret_text", std::string{})
                        : std::string{};
  if (!secret.empty()) {
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(box, "card");
    gtk_box_append(
        GTK_BOX(box),
        MakeLabel(T(ctx_, "⚠ 只显示一次，请立即保存（不会写日志）：",
                    "⚠ shown once — save it now (never logged):"),
                  "title-4", true));
    GtkWidget* value = MakeLabel(secret, "monospace", false);
    gtk_label_set_selectable(GTK_LABEL(value), TRUE);
    gtk_box_append(GTK_BOX(box), value);
    gtk_box_append(GTK_BOX(content_), box);
  }

  for (const auto& block : ArrayField(view_, "body")) {
    if (!block.is_object()) continue;
    const std::string kind = block.value("kind", std::string("text"));
    const std::string text =
        block.value("text", block.value("body", std::string{}));
    if (text.empty()) continue;
    gtk_box_append(GTK_BOX(content_),
                   kind == "heading" ? MakeHeading(text) : MakeBodyLabel(text));
  }

  const std::string link =
      view_.is_object() ? view_.value("url", std::string{}) : std::string{};
  if (!link.empty()) {
    GtkWidget* open =
        MakePillButton(T(ctx_, "打开链接", "Open link"),
                       "web-browser-symbolic",
                       G_CALLBACK(&ExtensionPage::OnOpenLink), this);
    gtk_widget_set_halign(open, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(content_), open);
  }

  const std::string pgp_key =
      view_.is_object() ? view_.value("pgp_key", std::string{})
                        : std::string{};
  if (!pgp_key.empty()) {
    GtkWidget* import =
        MakePillButton(T(ctx_, "导入 PGP 公钥", "Import PGP key"),
                       "dialog-password-symbolic",
                       G_CALLBACK(&ExtensionPage::OnImportPgp), this);
    gtk_widget_set_halign(import, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(content_), import);
  }

  const std::vector<nlohmann::json> forms = FormsOf(view_);
  for (std::size_t i = 0; i < forms.size(); ++i) {
    GtkWidget* reply = MakePillButton(
        forms[i].value("title", T(ctx_, "回复", "Reply")),
        "mail-reply-sender-symbolic",
        G_CALLBACK(&ExtensionPage::OnFormButton), this);
    g_object_set_data(G_OBJECT(reply), "spark-form-index",
                      GINT_TO_POINTER(static_cast<int>(i)));
    gtk_widget_set_halign(reply, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(content_), reply);
  }

  gtk_stack_set_visible_child_name(GTK_STACK(root_), "content");
}

void ExtensionPage::RenderText() {
  GtkWidget* heading =
      MakeLabel(view_.value("title", title_), "title-1", true);
  gtk_box_append(GTK_BOX(content_), heading);
  const std::string body =
      view_.value("text", view_.value("body", std::string{}));
  gtk_box_append(GTK_BOX(content_), MakeBodyLabel(body));
  gtk_stack_set_visible_child_name(GTK_STACK(root_), "content");
}

void ExtensionPage::RenderForm() {
  if (!form_.is_object()) form_ = view_.value("form", nlohmann::json::object());
  entries_.clear();

  const std::string title =
      form_.value("title", T(ctx_, "填写表单", "Fill in form"));
  gtk_box_append(GTK_BOX(content_), MakeLabel(title, "title-2", false));

  for (const auto& field : ArrayField(form_, "fields")) {
    if (!field.is_object()) continue;
    const std::string label = field.value(
        "label", field.value("key", std::string{}));
    const bool required = field.value("required", false);
    const std::string type = field.value("type", std::string("text"));

    GtkWidget* input = nullptr;
    if (type == "bool") {
      input = gtk_check_button_new_with_label(
          (label + (required ? " *" : "")).c_str());
      gtk_check_button_set_active(
          GTK_CHECK_BUTTON(input),
          field.value("initial", std::string{}) == "true");
      gtk_box_append(GTK_BOX(content_), input);
    } else if (type == "select") {
      gtk_box_append(
          GTK_BOX(content_),
          MakeLabel(label + (required ? " *" : ""), "heading", false));
      std::vector<std::string> labels;
      for (const auto& option : ArrayField(field, "options")) {
        if (!option.is_object()) continue;
        labels.push_back(option.value("label", option.value("value", "")));
      }
      std::vector<const char*> pointers;
      pointers.reserve(labels.size() + 1);
      for (const auto& text : labels) pointers.push_back(text.c_str());
      pointers.push_back(nullptr);
      GtkWidget* drop = gtk_drop_down_new_from_strings(pointers.data());
      const std::string initial = field.value("initial", std::string{});
      std::size_t selected = 0;
      const auto& options = ArrayField(field, "options");
      for (std::size_t i = 0; i < options.size(); ++i) {
        if (options[i].value("value", std::string{}) == initial) {
          selected = i;
          break;
        }
      }
      gtk_drop_down_set_selected(GTK_DROP_DOWN(drop), selected);
      input = drop;
      gtk_box_append(GTK_BOX(content_), drop);
    } else {
      gtk_box_append(
          GTK_BOX(content_),
          MakeLabel(label + (required ? " *" : ""), "heading", false));
      if (type == "multiline") {
        GtkWidget* text_view = gtk_text_view_new();
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text_view),
                                    GTK_WRAP_WORD_CHAR);
        gtk_widget_set_size_request(text_view, -1, 140);
        GtkWidget* toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        struct Spec {
          MarkdownAction action;
          const char* label;
        };
        static const Spec kSpecs[] = {
            {MarkdownAction::Bold, "B"},
            {MarkdownAction::Italic, "I"},
            {MarkdownAction::Link, "Link"},
            {MarkdownAction::Heading, "H2"},
            {MarkdownAction::Bullet, "•"},
            {MarkdownAction::Numbered, "1."},
            {MarkdownAction::Quote, ">"},
            {MarkdownAction::Code, "</>"},
        };
        const auto action_label = [this](MarkdownAction action) {
          switch (action) {
            case MarkdownAction::Bold:
              return T(ctx_, "粗体", "Bold");
            case MarkdownAction::Italic:
              return T(ctx_, "斜体", "Italic");
            case MarkdownAction::Link:
              return T(ctx_, "链接", "Link");
            case MarkdownAction::Heading:
              return T(ctx_, "标题", "Heading");
            case MarkdownAction::Bullet:
              return T(ctx_, "无序列表", "Bullet list");
            case MarkdownAction::Numbered:
              return T(ctx_, "有序列表", "Numbered list");
            case MarkdownAction::Quote:
              return T(ctx_, "引用", "Quote");
            case MarkdownAction::Code:
              return T(ctx_, "代码", "Code");
          }
          return std::string();
        };
        for (const Spec& spec : kSpecs) {
          const std::string tooltip = action_label(spec.action);
          const std::string label = spec.action == MarkdownAction::Link
                                        ? tooltip
                                        : std::string(spec.label);
          GtkWidget* button = gtk_button_new_with_label(label.c_str());
          gtk_widget_add_css_class(button, "flat");
          gtk_widget_set_tooltip_text(button, tooltip.c_str());
          g_object_set_data(G_OBJECT(button), "spark-markdown-view",
                            text_view);
          g_object_set_data(
              G_OBJECT(button), "spark-markdown-action",
              GINT_TO_POINTER(static_cast<int>(spec.action)));
          g_signal_connect(button, "clicked",
                           G_CALLBACK(OnMarkdownButton), nullptr);
          gtk_box_append(GTK_BOX(toolbar), button);
        }
        gtk_box_append(GTK_BOX(content_), toolbar);
        GtkWidget* scrolled = MakeScrolled(text_view);
        gtk_widget_add_css_class(scrolled, "card");
        input = text_view;
        gtk_box_append(GTK_BOX(content_), scrolled);
      } else {
        GtkWidget* entry = gtk_entry_new();
        const std::string initial = field.value("initial", std::string{});
        if (!initial.empty())
          gtk_editable_set_text(GTK_EDITABLE(entry), initial.c_str());
        input = entry;
        gtk_box_append(GTK_BOX(content_), entry);
      }
    }
    entries_.push_back(input);
  }

  GtkWidget* actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget* submit =
      MakePillButton(T(ctx_, "提交", "Submit"), "object-select-symbolic",
                     G_CALLBACK(&ExtensionPage::OnSubmit), this);
  submit_button_ = submit;
  gtk_box_append(GTK_BOX(actions), submit);
  GtkWidget* cancel =
      MakePillButton(T(ctx_, "取消", "Cancel"), "process-stop-symbolic",
                     G_CALLBACK(&ExtensionPage::OnBack), this);
  gtk_box_append(GTK_BOX(actions), cancel);
  gtk_box_append(GTK_BOX(content_), actions);

  gtk_stack_set_visible_child_name(GTK_STACK(root_), "content");
}

void ExtensionPage::SubmitForm() {
  if (form_busy_) return;
  const auto& fields = ArrayField(form_, "fields");
  nlohmann::json values = nlohmann::json::object();
  for (std::size_t i = 0; i < fields.size() && i < entries_.size(); ++i) {
    const std::string key = fields[i].value("key", std::string{});
    if (key.empty()) continue;
    std::string value;
    if (GTK_IS_CHECK_BUTTON(entries_[i])) {
      value = gtk_check_button_get_active(GTK_CHECK_BUTTON(entries_[i]))
                  ? "true"
                  : "false";
    } else if (GTK_IS_DROP_DOWN(entries_[i])) {
      const guint selected =
          gtk_drop_down_get_selected(GTK_DROP_DOWN(entries_[i]));
      const auto& options = ArrayField(fields[i], "options");
      if (selected < options.size()) {
        value = options[selected].value("value", std::string{});
      }
    } else if (GTK_IS_ENTRY(entries_[i])) {
      const char* text = gtk_editable_get_text(GTK_EDITABLE(entries_[i]));
      value = text == nullptr ? std::string{} : std::string(text);
    } else {
      GtkTextBuffer* buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(
          entries_[i]));
      GtkTextIter start{};
      GtkTextIter end{};
      gtk_text_buffer_get_bounds(buffer, &start, &end);
      char* text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
      value = text == nullptr ? std::string{} : std::string(text);
      g_free(text);
    }
    if (fields[i].value("required", false) && Trim(value).empty()) {
      if (ctx_.toast) {
        ctx_.toast(T(ctx_, "请填写: ", "Required: ") + key);
      }
      return;
    }
    values[key] = value;
  }

  nlohmann::json document = form_;
  document["values"] = std::move(values);

  form_busy_ = true;
  if (submit_button_ != nullptr) {
    gtk_widget_set_sensitive(submit_button_, FALSE);
  }
  const std::string pluginId = plugin_id_;
  const int generation = ++generation_;
  ctx_.worker->Submit([this, generation, pluginId, document] {
    nlohmann::json view;
    std::string message;
    std::string error;
    const bool ok = ctx_.plugins->Submit(pluginId, document, view, message,
                                         error);
    PostToMainThread([this, generation, ok, view, message, error] {
      if (generation != generation_) return;
      if (!ok) {
        // Keep the form editable and allow a retry after a failed submit.
        form_busy_ = false;
        if (submit_button_ != nullptr) {
          gtk_widget_set_sensitive(submit_button_, TRUE);
        }
        if (ctx_.toast) ctx_.toast(error);
        return;
      }
      // On success the view replaces the form; RenderView clears the state.
      if (!message.empty() && ctx_.toast) ctx_.toast(message);
      const std::string type =
          view.is_object() ? view.value("type", std::string{}) : std::string{};
      if (!type.empty() && type != "error") {
        view_ = view;
        item_ = view.value("item", item_);
        RenderView();
      } else {
        Load(item_, {});
      }
    });
  });
}

void ExtensionPage::ShowStatus(const std::string& icon,
                               const std::string& title,
                               const std::string& description,
                               GtkWidget* child) {
  adw_status_page_set_icon_name(ADW_STATUS_PAGE(status_), icon.c_str());
  adw_status_page_set_title(ADW_STATUS_PAGE(status_), title.c_str());
  adw_status_page_set_description(ADW_STATUS_PAGE(status_),
                                  description.c_str());
  adw_status_page_set_child(ADW_STATUS_PAGE(status_), child);
  gtk_stack_set_visible_child_name(GTK_STACK(root_), "status");
}

void ExtensionPage::OnRowActivated(AdwActionRow* row, gpointer data) {
  auto* self = static_cast<ExtensionPage*>(data);
  const int index = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "index"));
  const auto& items = ArrayField(self->view_, "items");
  if (index < 0 || index >= static_cast<int>(items.size())) return;
  const std::string id = items[static_cast<std::size_t>(index)].value(
      "id", std::string{});
  if (id.empty()) return;
  self->Load(id, {});
}

void ExtensionPage::OpenItemId(const std::string& id) {
  if (id.empty()) return;
  item_ = id;
  Load(id, {});
}

gboolean ExtensionPage::OnKeyPressed(GtkEventControllerKey*, guint keyval,
                                     guint, GdkModifierType state,
                                     gpointer data) {
  auto* self = static_cast<ExtensionPage*>(data);
  if (!self->view_.is_object() || !self->view_.contains("shortcuts") ||
      !self->view_.at("shortcuts").is_array()) {
    return FALSE;
  }
  // Page shortcuts are plain characters (no Ctrl/Alt); the module chose them
  // because they only apply while this page is open.
  if ((state & (GDK_CONTROL_MASK | GDK_ALT_MASK)) != 0) return FALSE;
  const guint lower = gdk_keyval_to_lower(keyval);
  if (lower < 32 || lower > 126) return FALSE;
  const std::string key(1, static_cast<char>(lower));
  for (const auto& entry : self->view_.at("shortcuts")) {
    if (!entry.is_object()) continue;
    if (entry.value("key", std::string{}) != key) continue;
    const std::string id = entry.value("id", std::string{});
    if (!id.empty()) {
      self->RunPageShortcut(id);
      return TRUE;
    }
  }
  return FALSE;
}

void ExtensionPage::RunPageShortcut(const std::string& id) {
  nlohmann::json context = {{"page", id_}};
  if (!item_.empty()) context["item"] = item_;
  const std::string pluginId = plugin_id_;
  const int generation = ++generation_;
  ctx_.worker->Submit([this, pluginId, id, context, generation] {
    nlohmann::json result;
    std::string error;
    const bool ok = ctx_.plugins->RunShortcut(
        "shortcut:" + pluginId + ":" + id, context, result, error);
    PostToMainThread([this, ok, result, error, generation] {
      if (generation != generation_) return;
      if (!ok) {
        ctx_.toast(error);
        return;
      }
      const std::string message = result.value("message", std::string{});
      if (!message.empty()) ctx_.toast(message);
      if (result.contains("view") && result.at("view").is_object()) {
        view_ = result.at("view");
        RenderView();
        return;
      }
      if (result.contains("item") && result.at("item").is_string()) {
        item_ = result.at("item").get<std::string>();
        Load(item_, {});
        return;
      }
      Refresh();
    });
  });
}

void ExtensionPage::OnOpenLink(GtkButton*, gpointer data) {
  auto* self = static_cast<ExtensionPage*>(data);
  const std::string url =
      self->view_.is_object() ? self->view_.value("url", std::string{})
                              : std::string{};
  if (url.empty()) return;
  if (!OpenUrl(url)) {
    self->ctx_.toast(T(self->ctx_, "无法打开链接", "Could not open the link"));
  }
}

void ExtensionPage::OnSearch(GtkSearchEntry* entry, gpointer data) {
  auto* self = static_cast<ExtensionPage*>(data);
  const char* text = gtk_editable_get_text(GTK_EDITABLE(entry));
  self->query_ = text == nullptr ? "" : text;
  self->item_.clear();
  self->next_.clear();
  self->Load({}, {});
}

void ExtensionPage::OnImportPgp(GtkButton*, gpointer data) {
  auto* self = static_cast<ExtensionPage*>(data);
  const std::string key =
      self->view_.is_object() ? self->view_.value("pgp_key", std::string{})
                              : std::string{};
  if (key.empty()) return;
  self->ctx_.toast(
      ImportPgpKey(key)
          ? T(self->ctx_, "已导入 PGP 公钥", "PGP public key imported")
          : T(self->ctx_, "导入失败，请检查 gpg", "Import failed; check gpg"));
}

void ExtensionPage::OnBack(GtkButton*, gpointer data) {
  auto* self = static_cast<ExtensionPage*>(data);
  self->form_ = nlohmann::json();
  self->entries_.clear();
  self->form_busy_ = false;
  self->submit_button_ = nullptr;
  const std::string back_item =
      self->view_.is_object()
          ? self->view_.value("back_item", std::string{})
          : std::string{};
  if (!back_item.empty() && back_item != self->item_) {
    self->Load(back_item, {});
    return;
  }
  if (!self->item_.empty()) {
    self->item_.clear();
    self->Load({}, {});
    return;
  }
  self->RenderView();
}

void ExtensionPage::OnReply(GtkButton*, gpointer data) {
  auto* self = static_cast<ExtensionPage*>(data);
  if (!self->view_.is_object() || !self->view_.contains("form")) return;
  ClearBox(self->content_);
  self->form_busy_ = false;
  self->submit_button_ = nullptr;
  self->RenderForm();
}

void ExtensionPage::OnFormButton(GtkButton* button, gpointer data) {
  auto* self = static_cast<ExtensionPage*>(data);
  const int index = GPOINTER_TO_INT(
      g_object_get_data(G_OBJECT(button), "spark-form-index"));
  const std::vector<nlohmann::json> forms = FormsOf(self->view_);
  if (index < 0 || index >= static_cast<int>(forms.size())) return;
  self->form_ = forms[static_cast<std::size_t>(index)];
  ClearBox(self->content_);
  self->RenderForm();
}

void ExtensionPage::OnSubmit(GtkButton*, gpointer data) {
  static_cast<ExtensionPage*>(data)->SubmitForm();
}

void ExtensionPage::OnRetry(GtkButton*, gpointer data) {
  auto* self = static_cast<ExtensionPage*>(data);
  self->Load(self->item_, {});
}

void ExtensionPage::OnLoadMore(GtkButton*, gpointer data) {
  auto* self = static_cast<ExtensionPage*>(data);
  const std::string next = self->view_.value("next", std::string{});
  if (!next.empty()) self->Load({}, next);
}

}  // namespace spark::gtk
