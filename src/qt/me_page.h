#pragma once

#include <QHBoxLayout>
#include <QLabel>
#include <QScrollArea>
#include <QStackedWidget>
#include <QWidget>

#include <string>

#include "qt/page.h"

namespace spark::qt {

// Account page: shows /api/v2/me.json for the stored token and the linked
// forum account. Signing in is still done through the TUI for now.
class MePage : public Page {
 public:
  explicit MePage(PageContext ctx);

  QWidget* Widget() override;
  std::string Title() const override { return T(ctx_, "我的", "Me"); }
  const char* Id() const override { return "me"; }

  void OnShown() override;
  void Refresh() override;

 private:
  void Build();
  void Load();
  void ShowStatus(const std::string& title, const std::string& description,
                  QWidget* action = nullptr);
  void ShowError(const std::string& message);

  PageContext ctx_;
  QStackedWidget* root_ = nullptr;
  QWidget* status_ = nullptr;
  QLabel* status_title_ = nullptr;
  QLabel* status_body_ = nullptr;
  QHBoxLayout* status_actions_ = nullptr;
  QScrollArea* content_ = nullptr;
  int generation_ = 0;
  bool loading_ = false;
  bool loaded_ = false;
};

}  // namespace spark::qt
