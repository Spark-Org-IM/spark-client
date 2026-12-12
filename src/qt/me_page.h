#pragma once

#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QScrollArea>
#include <QStackedWidget>
#include <QWidget>

#include <atomic>
#include <string>

#include "api/models.h"
#include "qt/page.h"

namespace spark::qt {

// Account page: shows /api/v2/me.json for the stored token and the linked
// forum account. When no token is stored it can run the RFC 8628 device
// authorisation flow itself, so the Windows build does not need the TUI.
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
  QWidget* MakeLoginActions();
  void ShowLoginDialog();
  void ShowPasswordLogin();
  void PollLogin(const DeviceCode& code, int generation);
  void SaveToken(const DeviceToken& token);
  void FinishSessionLogin();
  void SignOut();
  void FinishSignOut();

  PageContext ctx_;
  QStackedWidget* root_ = nullptr;
  QWidget* status_ = nullptr;
  QLabel* status_title_ = nullptr;
  QLabel* status_body_ = nullptr;
  QHBoxLayout* status_actions_ = nullptr;
  QScrollArea* content_ = nullptr;
  // Read from Worker threads as a cancellation token, so both counters are
  // atomic.
  std::atomic<int> generation_{0};
  std::atomic<int> login_generation_{0};
  QDialog* login_dialog_ = nullptr;
  bool signing_out_ = false;
  bool loading_ = false;
  bool loaded_ = false;
};

}  // namespace spark::qt
