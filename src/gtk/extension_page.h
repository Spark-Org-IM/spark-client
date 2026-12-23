#pragma once

#include <adwaita.h>
#include <gtk/gtk.h>

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "gtk/page.h"
#include "plugin/host.h"

namespace spark::gtk {

// One page contributed by an ABI 2 extension.
//
// The renderer is deliberately generic: it only understands the view documents
// documented in dev-docs/PLUGINS.md (list / detail / text / error plus an
// optional attached form), so a new extension needs no GTK code.
class ExtensionPage : public Page {
 public:
  ExtensionPage(PageContext ctx, PluginPage page);

  GtkWidget* Widget() override;
  std::string Title() const override { return title_; }
  const char* Id() const override { return id_.c_str(); }
  const std::string& PluginId() const { return plugin_id_; }

  void OnShown() override;
  void Refresh() override;
  void OpenItemId(const std::string& id) override;

 private:
  void Build();
  void Load(const std::string& item, const std::string& next);

  void RenderView();
  void RenderList();
  void RenderDetail();
  void RenderText();
  void RenderForm();
  void SubmitForm();

  void ShowStatus(const std::string& icon, const std::string& title,
                  const std::string& description, GtkWidget* child = nullptr);

  static void OnRowActivated(AdwActionRow* row, gpointer data);
  static void OnBack(GtkButton* button, gpointer data);
  static void OnOpenLink(GtkButton* button, gpointer data);
  static void OnSearch(GtkSearchEntry* entry, gpointer data);
  static gboolean OnKeyPressed(GtkEventControllerKey* controller, guint keyval,
                               guint keycode, GdkModifierType state,
                               gpointer data);
  void RunPageShortcut(const std::string& id);
  static void OnImportPgp(GtkButton* button, gpointer data);
  static void OnReply(GtkButton* button, gpointer data);
  static void OnFormButton(GtkButton* button, gpointer data);
  static void OnSubmit(GtkButton* button, gpointer data);
  static void OnRetry(GtkButton* button, gpointer data);
  static void OnLoadMore(GtkButton* button, gpointer data);

  PageContext ctx_;
  std::string plugin_id_;
  std::string id_;
  std::string title_;
  std::string icon_;

  GtkWidget* root_ = nullptr;
  GtkWidget* status_ = nullptr;
  GtkWidget* content_ = nullptr;

  nlohmann::json view_;
  nlohmann::json form_;
  std::vector<GtkWidget*> entries_;  // GtkEntry or GtkTextView, per form field
  GtkWidget* submit_button_ = nullptr;
  std::string item_;
  std::string next_;
  std::string query_;  // value of the optional list input (search)
  int generation_ = 0;
  bool loading_ = false;
  bool loaded_ = false;
  // A submit is on the wire. The reply may take a while, so ignore further
  // clicks instead of creating duplicate replies or private messages.
  bool form_busy_ = false;
};

}  // namespace spark::gtk
