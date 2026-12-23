#pragma once

#include <algorithm>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>
#include <nlohmann/json.hpp>

#include "plugin/host.h"
#include "worker.h"

namespace spark {

// Renders the pages contributed by ABI 2 extensions.
//
// The frontend knows nothing about individual features (forum, news, ...): it
// asks the host for the pages, calls View() for a page and renders the view
// document the extension returns. The document format is documented in
// dev-docs/PLUGINS.md and only ever grows new node types.
class ExtensionView {
 public:
  using StatusFn = std::function<void(std::string)>;
  using EditorFn = std::function<std::optional<std::string>(
      const std::string& initial, const std::string& prefix,
      std::string& error)>;
  using OpenFn = std::function<void(const std::string& url)>;
  using ImportFn = std::function<bool(const std::string& key)>;

  ExtensionView(PluginHost& plugins, Worker& worker, StatusFn status,
                EditorFn editor, OpenFn open, ImportFn import_key);

  void SetLanguage(const std::string& lang) { lang_ = lang; }
  // Terminal size, used to wrap text in the extension so every frontend shows
  // the same layout. Kept from the last render.
  void SetSize(int columns, int rows) {
    width_ = std::max(20, columns - 6);
    rows_ = std::max(8, rows);
  }

  // Called when the tab becomes visible. Loads the page list and the first
  // page on demand.
  void Activate();
  // Opens a specific contributed page; used by top bar shortcuts. `pluginId`
  // may be empty when the page id is unique.
  void OpenPage(const std::string& pluginId, const std::string& pageId,
                const std::string& item = {});
  // Forgets the current page and its cached view. Called when the user
  // enables or disables a module, so a page that disappeared cannot be
  // rendered from stale data.
  void ResetPages();
  // Re-fetches the current page (r / F5).
  void Reload();

  bool HandleEvent(const ftxui::Event& event);
  ftxui::Element Render();

  // True while an extension-provided form is open. The shell leaves Tab to the
  // form then, so it keeps moving between fields; outside a form Tab changes
  // the top bar page.
  bool HasActiveForm() const;

 private:
  struct FormState {
    bool active = false;
    bool busy = false;
    nlohmann::json doc;
    std::vector<std::string> values;
    std::vector<std::size_t> cursors;
    int field = 0;
    int token = 0;
    std::string pluginId;
    std::string message;
  };

  void LoadPages();
  void LoadView(const std::string& item, const std::string& next);
  void RunPageShortcut(const std::string& id);
  void OpenItem(int index);
  void OpenForm(int index = 0);
  void SubmitForm();
  void Back();
  bool HandleFormKey(const ftxui::Event& event);
  bool HandleQueryKey(const ftxui::Event& event);
  bool HandleListKey(const ftxui::Event& event);
  bool HandleDetailKey(const ftxui::Event& event);

  const PluginPage* CurrentPage() const;
  // URL of the selected list item or the open detail, if the view has one.
  std::string CurrentLink() const;
  std::string Tr(const std::string& zh, const std::string& en) const;
  std::string ViewType() const;
  ftxui::Element RenderPicker();
  ftxui::Element RenderList();
  ftxui::Element RenderDetail();
  ftxui::Element RenderForm();
  ftxui::Element RenderText();
  ftxui::Element RenderError();

  PluginHost& plugins_;
  Worker& worker_;
  StatusFn status_;
  EditorFn editor_;
  OpenFn open_;
  ImportFn import_key_;
  std::string lang_ = "zh-cn";

  std::vector<PluginPage> pages_;
  int page_ = -1;  // index into pages_, -1 = page picker
  int pageSelected_ = 0;

  nlohmann::json view_;
  std::string item_;   // opened item id, empty on a list page
  std::string next_;   // cursor for the next page of a list
  // Optional list input (search): the value is sent back as params.q.
  std::string query_;
  bool editing_query_ = false;
  std::string input_;
  std::size_t input_cursor_ = 0;
  std::vector<std::string> trail_;  // item ids for Back()
  int selected_ = 0;
  int scroll_ = 0;
  bool loading_ = false;
  std::string error_;
  int generation_ = 0;
  int width_ = 80;
  int rows_ = 24;

  FormState form_;
  int formToken_ = 0;
};

}  // namespace spark
