#pragma once

#include <adwaita.h>
#include <gtk/gtk.h>

#include <atomic>
#include <string>

#include <nlohmann/json.hpp>

#include "gtk/page.h"

namespace spark::gtk {

struct PasswordLoginUi;

// Account page: shows /api/v2/me.json for the stored token and the linked
// forum account. When no token is stored it runs the RFC 8628 device
// authorisation flow itself, so the GTK build does not need the TUI.
class MePage : public Page {
 public:
  explicit MePage(PageContext ctx);

  GtkWidget* Widget() override;
  std::string Title() const override { return T(ctx_, "我的", "Me"); }
  const char* Id() const override { return "me"; }

  void OnShown() override;
  void Refresh() override;

 private:
  void Build();
  void Load();
  void ShowStatus(const std::string& icon, const std::string& title,
                  const std::string& description, GtkWidget* child = nullptr);
  void ShowError(const std::string& message);
  void ShowLoginDialog();
  void ShowPasswordLogin();
  void AdoptSession(PasswordLoginUi* state, const std::string& cookie,
                    const std::string& user);
  void BeginSudoForToken(PasswordLoginUi* state);
  void CheckSudoForToken(PasswordLoginUi* state, const nlohmann::json& status,
                         bool after_verify);
  void SubmitSudoForToken(PasswordLoginUi* state,
                          const nlohmann::json& body);
  void MintSessionToken(const std::string& cookie, int generation,
                        PasswordLoginUi* state);
  void FinishSessionLogin();
  void PollLogin(const DeviceCode& code, int generation);
  void SaveToken(const DeviceToken& token);
  void SignOut();
  void FinishSignOut();
  GtkWidget* MakeLoginButton();

  static void OnRetry(GtkButton* button, gpointer data);
  static void OnLogin(GtkButton* button, gpointer data);
  static void OnPasswordLogin(GtkButton* button, gpointer data);
  static void OnPasswordSubmit(GtkButton* button, gpointer data);
  static void OnSignOut(GtkButton* button, gpointer data);
  static void OnCopyCode(GtkButton* button, gpointer data);
  static void OnOpenCode(GtkButton* button, gpointer data);
  static void OnDeviceDialogClosed(AdwDialog* dialog, gpointer data);

  PageContext ctx_;
  GtkWidget* root_ = nullptr;
  GtkWidget* status_ = nullptr;
  AdwDialog* login_dialog_ = nullptr;
  // Read from Worker threads as a cancellation token.
  std::atomic<int> login_generation_{0};
  int generation_ = 0;
  bool signing_out_ = false;
  bool loading_ = false;
  bool loaded_ = false;
};

}  // namespace spark::gtk
