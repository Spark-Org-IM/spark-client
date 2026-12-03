#include "gtk/detail.h"

#include <adwaita.h>

#include <string>
#include <utility>
#include <vector>

#include "gtk/widgets.h"
#include "i18n.h"

namespace spark::gtk {
namespace {

std::string JsonString(const nlohmann::json& object, const char* key) {
  if (!object.is_object() || !object.contains(key) ||
      !object.at(key).is_string()) {
    return {};
  }
  return object.at(key).get<std::string>();
}

std::string Join(const std::vector<std::string>& parts,
                 const std::string& separator) {
  std::string out;
  for (const std::string& part : parts) {
    if (part.empty()) continue;
    if (!out.empty()) out += separator;
    out += part;
  }
  return out;
}

// Collects a string array from a JSON object. Non-string entries are skipped.
std::vector<std::string> StringList(const nlohmann::json& object,
                                    const char* key) {
  std::vector<std::string> values;
  if (!object.is_object() || !object.contains(key) ||
      !object.at(key).is_array()) {
    return values;
  }
  for (const auto& entry : object.at(key)) {
    if (entry.is_string()) values.push_back(entry.get<std::string>());
  }
  return values;
}

class Builder {
 public:
  explicit Builder(const PageContext&) {
    box_ = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_set_margin_top(box_, 24);
    gtk_widget_set_margin_bottom(box_, 32);
    gtk_widget_set_margin_start(box_, 18);
    gtk_widget_set_margin_end(box_, 18);
  }

  void AddTitle(const std::string& text) {
    if (text.empty()) return;
    GtkWidget* label = MakeLabel(text, "title-1", true);
    gtk_label_set_selectable(GTK_LABEL(label), TRUE);
    gtk_box_append(GTK_BOX(box_), label);
  }

  void AddMeta(const std::string& text) {
    if (text.empty()) return;
    gtk_box_append(GTK_BOX(box_), MakeDimLabel(text, true));
  }

  void AddHeading(const std::string& text) {
    if (text.empty()) return;
    GtkWidget* heading = MakeHeading(text);
    gtk_widget_set_margin_top(heading, 6);
    gtk_box_append(GTK_BOX(box_), heading);
  }

  void AddField(const std::string& label, const std::string& value) {
    if (value.empty()) return;
    if (fields_ == nullptr) {
      fields_ = MakeFieldList();
      gtk_box_append(GTK_BOX(box_), fields_);
    }
    spark::gtk::AddField(fields_, label, value);
  }

  void AddRaw(const nlohmann::json& data) {
    gtk_box_append(GTK_BOX(box_), MakeRawExpander(data));
  }

  void AddWidget(GtkWidget* widget) {
    if (widget != nullptr) gtk_box_append(GTK_BOX(box_), widget);
  }

  GtkWidget* Build() { return MakeScrolled(MakeClamp(box_)); }

 private:
  GtkWidget* box_ = nullptr;
  GtkWidget* fields_ = nullptr;
};

std::string DisplayName(const nlohmann::json& user) {
  for (const char* key : {"fullName", "display_name", "displayName"}) {
    const std::string value = JsonString(user, key);
    if (!value.empty()) return value;
  }
  return {};
}

}  // namespace

DetailHandle::DetailHandle(std::string lang) : lang_(std::move(lang)) {
  stack_ = gtk_stack_new();
  g_object_add_weak_pointer(G_OBJECT(stack_),
                            reinterpret_cast<gpointer*>(&stack_));

  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
  gtk_widget_set_hexpand(box, TRUE);
  gtk_widget_set_vexpand(box, TRUE);
  gtk_box_append(GTK_BOX(box), MakeSpinner());
  gtk_stack_add_named(GTK_STACK(stack_), box, "loading");
  gtk_stack_set_visible_child_name(GTK_STACK(stack_), "loading");
}

DetailHandle::~DetailHandle() {
  if (stack_ != nullptr) {
    g_object_remove_weak_pointer(G_OBJECT(stack_),
                                 reinterpret_cast<gpointer*>(&stack_));
  }
}

GtkWidget* DetailHandle::Widget() { return stack_; }

void DetailHandle::SetContent(GtkWidget* content) {
  if (content == nullptr) return;
  if (stack_ == nullptr) {
    g_object_ref_sink(content);
    g_object_unref(content);
    return;
  }
  gtk_stack_add_named(GTK_STACK(stack_), content, "content");
  gtk_stack_set_visible_child_name(GTK_STACK(stack_), "content");
}

void DetailHandle::SetError(const std::string& message) {
  if (stack_ == nullptr) return;
  GtkWidget* status =
      MakeStatusPage("dialog-warning-symbolic",
                     Tr("加载失败", "Could not load", lang_), message);
  gtk_stack_add_named(GTK_STACK(stack_), status, "error");
  gtk_stack_set_visible_child_name(GTK_STACK(stack_), "error");
}

GtkWidget* BuildMeDetail(const PageContext& ctx, const nlohmann::json& data,
                         GtkWidget* action) {
  const nlohmann::json* user = &data;
  if (data.is_object() && data.contains("user") &&
      data.at("user").is_object()) {
    user = &data.at("user");
  }

  Builder builder(ctx);
  const std::string username = JsonString(*user, "username");
  builder.AddTitle(username.empty() ? Tr("账号", "Account", ctx.lang) : username);

  std::vector<std::string> meta;
  meta.push_back(DisplayName(*user));
  meta.push_back(JsonString(*user, "role"));
  builder.AddMeta(Join(meta, " · "));

  builder.AddField(Tr("显示名", "Display name", ctx.lang), DisplayName(*user));
  builder.AddField(Tr("最近在线", "Last seen", ctx.lang),
                   JsonString(*user, "lastSeenAt"));
  builder.AddField(Tr("显示邮箱", "Display email", ctx.lang),
                   JsonString(*user, "displayEmail"));
  builder.AddField(Tr("声明邮箱", "Declared emails", ctx.lang),
                   Join(StringList(*user, "emails"), ", "));
  builder.AddField(Tr("PGP 指纹", "PGP fingerprint", ctx.lang),
                   JsonString(*user, "pgpFingerprint"));
  builder.AddField(Tr("PGP 算法", "PGP algorithm", ctx.lang),
                   JsonString(*user, "pgpAlgorithm"));
  builder.AddField(Tr("PGP 创建时间", "PGP created", ctx.lang),
                   JsonString(*user, "pgpCreatedAt"));

  if (ctx.config != nullptr && !ctx.config->forum.Empty()) {
    builder.AddHeading(Tr("论坛账号", "Forum account", ctx.lang));
    builder.AddField(Tr("用户名", "Username", ctx.lang),
                     ctx.config->forum.username);
    builder.AddField(Tr("显示名", "Display name", ctx.lang),
                     ctx.config->forum.displayName);
  }

  builder.AddWidget(action);
  if (ctx.config != nullptr && ctx.config->showRawDetails) {
    builder.AddRaw(data);
  }
  return builder.Build();
}

}  // namespace spark::gtk
