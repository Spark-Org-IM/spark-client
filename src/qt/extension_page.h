#pragma once

#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QWidget>

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "qt/page.h"
#include "plugin/host.h"

namespace spark::qt {

// One page contributed by an ABI 2 extension.
//
// The renderer is deliberately generic: it only understands the view documents
// documented in dev-docs/PLUGINS.md (list / detail / text / error plus an
// optional attached form), so a new extension needs no Qt code.
class ExtensionPage : public Page {
 public:
  ExtensionPage(PageContext ctx, PluginPage page);

  QWidget* Widget() override;
  std::string Title() const override { return title_; }
  const char* Id() const override { return id_.c_str(); }

  void OnShown() override;
  void Refresh() override;
  void OpenItemId(const std::string& id) override;
  bool HandlePlainKey(const std::string& key) override;

 private:
  void Build();
  void Load(const std::string& item, const std::string& next);

  void RenderView();
  void RenderList();
  void RenderDetail();
  void RenderText();
  void RenderForm();
  void SubmitForm();

  void ShowStatus(const std::string& title, const std::string& description,
                  QWidget* action = nullptr);
  void RunPageShortcut(const std::string& id);

  PageContext ctx_;
  std::string plugin_id_;
  std::string id_;
  std::string title_;
  std::string icon_;

  QStackedWidget* root_ = nullptr;
  QWidget* status_ = nullptr;
  QLabel* status_title_ = nullptr;
  QLabel* status_body_ = nullptr;
  QHBoxLayout* status_actions_ = nullptr;
  QScrollArea* scroller_ = nullptr;
  QWidget* content_ = nullptr;
  QVBoxLayout* content_layout_ = nullptr;

  nlohmann::json view_;
  nlohmann::json form_;
  std::vector<QWidget*> entries_;  // QLineEdit or QPlainTextEdit per field
  QPushButton* submit_button_ = nullptr;
  std::string item_;
  std::string next_;
  std::string query_;
  int generation_ = 0;
  bool loading_ = false;
  bool loaded_ = false;
  // A submit is on the wire. The reply may take a while, so ignore further
  // clicks instead of creating duplicate replies or private messages.
  bool form_busy_ = false;
};

}  // namespace spark::qt
