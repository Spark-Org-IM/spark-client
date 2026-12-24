#include "ui/extension_view.h"

#include <algorithm>
#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "markdown.h"
#include "util.h"

namespace spark {
namespace {

using ftxui::bold;
using ftxui::border;
using ftxui::color;
using ftxui::Element;
using ftxui::Elements;
using ftxui::filler;
using ftxui::inverted;
using ftxui::hbox;
using ftxui::nothing;
using ftxui::separator;
using ftxui::text;
using ftxui::vbox;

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

Elements ScrollLines(const std::vector<std::string>& lines, int& scroll,
                     int height, std::size_t secret_begin = 0,
                     std::size_t secret_end = 0) {
  const int max_scroll =
      std::max(0, static_cast<int>(lines.size()) - std::max(1, height));
  scroll = std::clamp(scroll, 0, max_scroll);

  Elements view;
  for (int i = 0; i < height && scroll + i < static_cast<int>(lines.size());
       ++i) {
    const std::size_t index = static_cast<std::size_t>(scroll + i);
    Element line = text(lines[index]);
    if (index >= secret_begin && index < secret_end) {
      line = line | color(ftxui::Color::Yellow) | bold;
    }
    view.push_back(line);
  }
  if (view.empty()) view.push_back(text("—"));
  return view;
}

const nlohmann::json& ArrayField(const nlohmann::json& doc, const char* key) {
  static const nlohmann::json kEmpty = nlohmann::json::array();
  if (!doc.is_object() || !doc.contains(key)) return kEmpty;
  const nlohmann::json& value = doc.at(key);
  return value.is_array() ? value : kEmpty;
}

// Views may offer one attached form ("form") or several ("forms", e.g. an
// approve and a deny action). Both shapes are accepted by every frontend.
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

// A "select" field stores the option value, not its label. Unknown values are
// shown verbatim so a server-side default still renders.
std::string SelectLabel(const nlohmann::json& field,
                        const std::string& value) {
  for (const auto& option : ArrayField(field, "options")) {
    if (option.value("value", std::string{}) == value) {
      return option.value("label", value);
    }
  }
  return value;
}

std::string CycleSelect(const nlohmann::json& field,
                        const std::string& value) {
  const auto& options = ArrayField(field, "options");
  if (options.empty()) return value;
  std::size_t index = 0;
  for (std::size_t i = 0; i < options.size(); ++i) {
    if (options[i].value("value", std::string{}) == value) {
      index = i;
      break;
    }
  }
  index = (index + 1) % options.size();
  return options[index].value("value", value);
}

}  // namespace

ExtensionView::ExtensionView(PluginHost& plugins, Worker& worker,
                             StatusFn status, EditorFn editor, OpenFn open,
                             ImportFn import_key)
    : plugins_(plugins),
      worker_(worker),
      status_(std::move(status)),
      editor_(std::move(editor)),
      open_(std::move(open)),
      import_key_(std::move(import_key)) {}

std::string ExtensionView::Tr(const std::string& zh,
                              const std::string& en) const {
  return ToLower(Trim(lang_)).rfind("en", 0) == 0 ? en : zh;
}

const PluginPage* ExtensionView::CurrentPage() const {
  if (page_ < 0 || page_ >= static_cast<int>(pages_.size())) return nullptr;
  return &pages_[static_cast<std::size_t>(page_)];
}

std::string ExtensionView::ViewType() const {
  if (!view_.is_object()) return {};
  return view_.value("type", std::string{});
}

std::string ExtensionView::CurrentLink() const {
  if (!view_.is_object()) return {};
  if (ViewType() == "list") {
    const nlohmann::json& items = ArrayField(view_, "items");
    if (selected_ >= 0 &&
        selected_ < static_cast<int>(items.size()) &&
        items[static_cast<std::size_t>(selected_)].is_object()) {
      return items[static_cast<std::size_t>(selected_)]
          .value("url", std::string{});
    }
    return {};
  }
  return view_.value("url", std::string{});
}

void ExtensionView::LoadPages() {
  pages_ = plugins_.Pages();
  if (page_ >= static_cast<int>(pages_.size())) page_ = -1;
  pageSelected_ = std::clamp(pageSelected_, 0,
                             std::max(0, static_cast<int>(pages_.size()) - 1));
}

void ExtensionView::Activate() {
  LoadPages();
  if (pages_.empty()) return;
  // A single page needs no picker.
  if (page_ < 0 && pages_.size() == 1) page_ = 0;
  if (page_ >= 0 && !view_.is_object()) {
    LoadView({}, {});
  } else if (page_ < 0) {
    pageSelected_ = 0;
  }
}

void ExtensionView::OpenPage(const std::string& pluginId,
                             const std::string& pageId,
                             const std::string& item) {
  LoadPages();
  for (int i = 0; i < static_cast<int>(pages_.size()); ++i) {
    const PluginPage& page = pages_[static_cast<std::size_t>(i)];
    if (page.id != pageId) continue;
    if (!pluginId.empty() && page.pluginId != pluginId) continue;
    if (page_ == i && !form_.active && view_.is_object()) {
      pageSelected_ = i;
      return;
    }
    page_ = i;
    pageSelected_ = i;
    item_.clear();
    next_.clear();
    trail_.clear();
    selected_ = 0;
    scroll_ = 0;
    form_.active = false;
    view_ = nlohmann::json::object();
    error_.clear();
    query_.clear();
    editing_query_ = false;
    if (!item.empty()) {
      item_ = item;
      trail_.push_back(item);
      LoadView(item, {});
    } else {
      LoadView({}, {});
    }
    return;
  }
}

void ExtensionView::ResetPages() {
  // Invalidate in-flight worker results before clearing the state.
  ++generation_;
  pages_.clear();
  page_ = -1;
  pageSelected_ = 0;
  item_.clear();
  next_.clear();
  trail_.clear();
  selected_ = 0;
  scroll_ = 0;
  form_.active = false;
  form_.busy = false;
  view_ = nlohmann::json::object();
  error_.clear();
  loading_ = false;
  query_.clear();
  editing_query_ = false;
  input_.clear();
  input_cursor_ = 0;
}

void ExtensionView::Reload() {
  if (form_.active) {
    form_.active = false;
  }
  if (page_ < 0) {
    LoadPages();
    return;
  }
  if (!item_.empty() && ViewType() == "detail") {
    LoadView(item_, {});
  } else {
    LoadView({}, {});
  }
}

void ExtensionView::LoadView(const std::string& item, const std::string& next) {
  const PluginPage* page = CurrentPage();
  if (page == nullptr) return;

  const std::string pluginId = page->pluginId;
  nlohmann::json params = {{"page", page->id}, {"width", width_}};
  if (!item.empty()) params["item"] = item;
  if (!next.empty()) params["next"] = next;
  if (!query_.empty()) params["q"] = query_;

  const bool append = !next.empty() && ViewType() == "list";
  ++generation_;
  const int generation = generation_;
  loading_ = true;
  error_.clear();
  if (!append) item_ = item;

  worker_.Submit([this, pluginId, params, generation, append] {
    nlohmann::json view;
    plugins_.View(pluginId, params, view);
    worker_.Post([this, generation, view, append] {
      if (generation != generation_) return;
      loading_ = false;
      const std::string type = view.is_object()
                                   ? view.value("type", std::string{})
                                   : std::string{};
      if (type == "error") {
        error_ = view.value("message", std::string{});
        if (!view_.is_object()) view_ = view;
        return;
      }
      if (append && ViewType() == "list" && type == "list") {
        // Append the new rows to the existing list while carrying the fresh
        // page metadata (next cursor, unread counters, form actions) over.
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
        return;
      }
      view_ = view;
      selected_ = 0;
      scroll_ = 0;
    });
  });
}

void ExtensionView::RunPageShortcut(const std::string& id) {
  const PluginPage* page = CurrentPage();
  if (page == nullptr) return;
  const std::string pluginId = page->pluginId;
  nlohmann::json context = {{"page", page->id}};
  if (!item_.empty()) context["item"] = item_;

  ++generation_;
  const int generation = generation_;
  loading_ = true;
  worker_.Submit([this, pluginId, id, context, generation] {
    nlohmann::json result;
    std::string error;
    const bool ok = plugins_.RunShortcut(
        "shortcut:" + pluginId + ":" + id, context, result, error);
    worker_.Post([this, ok, result, error, generation] {
      if (generation != generation_) return;
      loading_ = false;
      if (!ok) {
        if (status_) status_(error);
        return;
      }
      const std::string message = result.value("message", std::string{});
      if (!message.empty() && status_) status_(message);
      if (result.contains("view") && result.at("view").is_object()) {
        view_ = result.at("view");
        const std::string item = view_.value("item", std::string{});
        if (!item.empty()) item_ = item;
        selected_ = 0;
        scroll_ = 0;
        return;
      }
      if (result.contains("item") && result.at("item").is_string()) {
        LoadView(result.at("item").get<std::string>(), {});
        return;
      }
      Reload();
    });
  });
}

void ExtensionView::OpenItem(int index) {
  const auto& items = ArrayField(view_, "items");
  if (index < 0 || index >= static_cast<int>(items.size())) return;
  const nlohmann::json& entry = items[static_cast<std::size_t>(index)];
  const std::string id = entry.value("id", std::string{});
  if (id.empty()) return;
  if (ViewType() == "list") trail_.push_back(id);
  LoadView(id, {});
}

void ExtensionView::OpenForm(int index) {
  const std::vector<nlohmann::json> forms = FormsOf(view_);
  if (index < 0 || index >= static_cast<int>(forms.size())) return;
  form_ = FormState{};
  form_.token = ++formToken_;
  form_.doc = forms[static_cast<std::size_t>(index)];
  if (const PluginPage* page = CurrentPage()) form_.pluginId = page->pluginId;
  form_.active = true;
  for (const auto& field : ArrayField(form_.doc, "fields")) {
    std::string initial = field.value("initial", std::string{});
    if (field.value("type", std::string("text")) == "select" &&
        initial.empty()) {
      const auto& options = ArrayField(field, "options");
      if (!options.empty()) initial = options[0].value("value", std::string{});
    }
    form_.values.push_back(initial);
    form_.cursors.push_back(initial.size());
  }
  if (form_.values.empty()) SubmitForm();
}

void ExtensionView::SubmitForm() {
  if (!form_.active) return;
  const auto& fields = ArrayField(form_.doc, "fields");

  nlohmann::json values = nlohmann::json::object();
  for (std::size_t i = 0; i < fields.size() && i < form_.values.size(); ++i) {
    const nlohmann::json& field = fields[i];
    const std::string key = field.value("key", std::string{});
    if (key.empty()) continue;
    const std::string& value = form_.values[i];
    if (field.value("required", false) && Trim(value).empty()) {
      form_.message = Tr("请填写: ", "Required: ") + key;
      form_.field = static_cast<int>(i);
      return;
    }
    values[key] = value;
  }

  nlohmann::json doc = form_.doc;
  doc["values"] = std::move(values);

  form_.busy = true;
  form_.message.clear();
  const std::string pluginId = form_.pluginId;
  const int generation = generation_;
  const int token = form_.token;
  worker_.Submit([this, pluginId, doc, generation, token] {
    nlohmann::json view;
    std::string message;
    std::string error;
    const bool ok = plugins_.Submit(pluginId, doc, view, message, error);
    worker_.Post([this, ok, view, message, error, generation, token] {
      if (generation != generation_ || token != form_.token ||
          !form_.active) {
        return;
      }
      form_.busy = false;
      if (!ok) {
        form_.message = error;
        return;
      }
      form_.active = false;
      if (!message.empty() && status_) status_(message);
      const std::string type =
          view.is_object() ? view.value("type", std::string{}) : std::string{};
      if (!type.empty() && type != "error") {
        view_ = view;
        const std::string item = view.value("item", std::string{});
        if (!item.empty()) item_ = item;
        selected_ = 0;
        scroll_ = 0;
        ++generation_;
      } else {
        ++generation_;
        Reload();
      }
    });
  });
}

void ExtensionView::Back() {
  if (view_.is_object()) {
    const std::string back = view_.value("back_item", std::string{});
    if (!back.empty() && back != item_) {
      LoadView(back, {});
      return;
    }
  }
  if (!item_.empty()) {
    item_.clear();
    trail_.clear();
    LoadView({}, {});
    return;
  }
  if (pages_.size() > 1) {
    page_ = -1;
    pageSelected_ = 0;
    view_ = nlohmann::json();
  }
}

bool ExtensionView::HasActiveForm() const { return form_.active; }

bool ExtensionView::HandleEvent(const ftxui::Event& event) {
  if (form_.active) return HandleFormKey(event);
  if (pages_.empty()) return false;
  if (editing_query_) return HandleQueryKey(event);

  if (page_ < 0) {
    const int count = static_cast<int>(pages_.size());
    if (event == ftxui::Event::ArrowUp || event == ftxui::Event::TabReverse) {
      pageSelected_ = (pageSelected_ + count - 1) % count;
      return true;
    }
    if (event == ftxui::Event::ArrowDown || event == ftxui::Event::Tab) {
      pageSelected_ = (pageSelected_ + 1) % count;
      return true;
    }
    if (event == ftxui::Event::Return) {
      page_ = pageSelected_;
      view_ = nlohmann::json();
      LoadView({}, {});
      return true;
    }
    return false;
  }

  // Page-scoped shortcuts: the view itself chose the key, because it only
  // applies while this page is open. The user does not configure these.
  if (view_.is_object() && view_.contains("shortcuts") &&
      view_.at("shortcuts").is_array() && event.is_character()) {
    const std::string& input = event.input();
    for (const auto& entry : view_.at("shortcuts")) {
      if (!entry.is_object()) continue;
      const std::string key = entry.value("key", std::string{});
      const std::string id = entry.value("id", std::string{});
      if (key.empty() || id.empty() || input != key) continue;
      RunPageShortcut(id);
      return true;
    }
  }

  // A list may ask for a query (search). '/' starts editing, Enter reloads.
  if (ViewType() == "list" && event == ftxui::Event::Character('/')) {
    input_ = query_;
    if (view_.contains("input") && view_.at("input").is_object() &&
        input_.empty()) {
      input_ = view_.at("input").value("value", std::string{});
    }
    input_cursor_ = input_.size();
    editing_query_ = true;
    return true;
  }

  // A view may carry a URL (platform links, contacts, ...). Opening it is
  // the frontend's job, so the extension never launches anything itself.
  if (event == ftxui::Event::Character('o')) {
    const std::string link = CurrentLink();
    if (link.empty()) {
      status_(Tr("没有可打开的链接", "No link to open"));
    } else {
      open_(link);
    }
    return true;
  }

  // Contact details may carry an ASCII-armored key; the frontend owns the
  // actual gpg call, so a view cannot run commands.
  if (event == ftxui::Event::Character('i')) {
    const std::string key =
        view_.is_object() ? view_.value("pgp_key", std::string{}) : std::string{};
    if (key.empty()) {
      status_(Tr("没有可导入的公钥", "No public key to import"));
    } else if (import_key_(key)) {
      status_(Tr("已导入 PGP 公钥", "PGP public key imported"));
    } else {
      status_(Tr("导入失败，请检查 gpg", "Import failed; check gpg"));
    }
    return true;
  }

  const std::string type = ViewType();
  if (type == "list") return HandleListKey(event);
  if (type == "detail" || type == "text" || type == "error") {
    return HandleDetailKey(event);
  }
  // Unknown node type: keep Esc useful.
  if (event == ftxui::Event::Escape) {
    Back();
    return true;
  }
  return false;
}

bool ExtensionView::HandleQueryKey(const ftxui::Event& event) {
  if (event == ftxui::Event::Escape) {
    editing_query_ = false;
    return true;
  }
  if (event == ftxui::Event::Return) {
    editing_query_ = false;
    query_ = input_;
    selected_ = 0;
    scroll_ = 0;
    item_.clear();
    next_.clear();
    LoadView({}, {});
    return true;
  }
  if (event == ftxui::Event::Backspace) {
    if (input_cursor_ > 0) {
      std::size_t start = input_cursor_ - 1;
      while (start > 0 &&
             (static_cast<unsigned char>(input_[start]) & 0xC0) == 0x80) {
        --start;
      }
      input_.erase(start, input_cursor_ - start);
      input_cursor_ = start;
    }
    return true;
  }
  if (event == ftxui::Event::ArrowLeft) {
    if (input_cursor_ > 0) {
      --input_cursor_;
      while (input_cursor_ > 0 &&
             (static_cast<unsigned char>(input_[input_cursor_]) & 0xC0) ==
                 0x80) {
        --input_cursor_;
      }
    }
    return true;
  }
  if (event == ftxui::Event::ArrowRight) {
    if (input_cursor_ < input_.size()) {
      ++input_cursor_;
      while (input_cursor_ < input_.size() &&
             (static_cast<unsigned char>(input_[input_cursor_]) & 0xC0) ==
                 0x80) {
        ++input_cursor_;
      }
    }
    return true;
  }
  if (event.is_character()) {
    const std::string text = event.character();
    input_.insert(input_cursor_, text);
    input_cursor_ += text.size();
    return true;
  }
  return true;
}

bool ExtensionView::HandleListKey(const ftxui::Event& event) {
  const int count = static_cast<int>(ArrayField(view_, "items").size());
  if (event == ftxui::Event::ArrowUp) {
    selected_ = std::max(0, selected_ - 1);
    return true;
  }
  if (event == ftxui::Event::ArrowDown) {
    selected_ = std::min(std::max(0, count - 1), selected_ + 1);
    return true;
  }
  if (event == ftxui::Event::PageUp) {
    selected_ = std::max(0, selected_ - 10);
    return true;
  }
  if (event == ftxui::Event::PageDown) {
    selected_ = std::min(std::max(0, count - 1), selected_ + 10);
    return true;
  }
  if (event == ftxui::Event::Return) {
    OpenItem(selected_);
    return true;
  }
  if (event == ftxui::Event::Character('e') ||
      event == ftxui::Event::Character('n')) {
    OpenForm();
    return true;
  }
  if (event.is_character() && event.character().size() == 1 &&
      event.character()[0] >= '1' && event.character()[0] <= '9') {
    const int index = event.character()[0] - '1';
    if (index < static_cast<int>(FormsOf(view_).size())) {
      OpenForm(index);
      return true;
    }
  }
  if (event == ftxui::Event::Character('m')) {
    const std::string next = view_.value("next", std::string{});
    if (!next.empty()) LoadView({}, next);
    return true;
  }
  if (event == ftxui::Event::Character('r') || event == ftxui::Event::F5) {
    Reload();
    return true;
  }
  if (event == ftxui::Event::Escape || event == ftxui::Event::Character('q')) {
    if (pages_.size() > 1) {
      Back();
      return true;
    }
    return false;
  }
  return true;
}

bool ExtensionView::HandleDetailKey(const ftxui::Event& event) {
  if (event == ftxui::Event::ArrowUp) {
    scroll_ = std::max(0, scroll_ - 1);
    return true;
  }
  if (event == ftxui::Event::ArrowDown) {
    scroll_ += 1;
    return true;
  }
  if (event == ftxui::Event::PageUp) {
    scroll_ = std::max(0, scroll_ - 10);
    return true;
  }
  if (event == ftxui::Event::PageDown) {
    scroll_ += 10;
    return true;
  }
  if (event == ftxui::Event::Character('e')) {
    OpenForm();
    return true;
  }
  if (event.is_character() && event.character().size() == 1 &&
      event.character()[0] >= '1' && event.character()[0] <= '9') {
    const int index = event.character()[0] - '1';
    if (index < static_cast<int>(FormsOf(view_).size())) {
      OpenForm(index);
      return true;
    }
  }
  if (event == ftxui::Event::Character('r') || event == ftxui::Event::F5) {
    Reload();
    return true;
  }
  if (event == ftxui::Event::Escape || event == ftxui::Event::Character('q')) {
    Back();
    return true;
  }
  return true;
}

bool ExtensionView::HandleFormKey(const ftxui::Event& event) {
  if (event == ftxui::Event::Escape) {
    form_ = FormState{};
    ++formToken_;
    return true;
  }
  if (form_.busy) return true;

  const int count = static_cast<int>(form_.values.size());
  const bool submit = event == ftxui::Event::F5 ||
                      event.input() == std::string(1, '\x12');
  if (count == 0) {
    if (submit || event == ftxui::Event::Return) SubmitForm();
    return true;
  }

  if (event == ftxui::Event::Tab || event == ftxui::Event::ArrowDown) {
    form_.field = (form_.field + 1) % count;
    return true;
  }
  if (event == ftxui::Event::TabReverse || event == ftxui::Event::ArrowUp) {
    form_.field = (form_.field + count - 1) % count;
    return true;
  }
  if (event == ftxui::Event::Return) {
    const auto& fields = ArrayField(form_.doc, "fields");
    const std::size_t index = static_cast<std::size_t>(form_.field);
    const std::string type =
        index < fields.size() ? fields[index].value("type", std::string{})
                              : std::string{};
    if (type == "bool") {
      std::string& value = form_.values[index];
      value = value == "true" ? "false" : "true";
      if (form_.field + 1 < count) {
        ++form_.field;
      } else {
        SubmitForm();
      }
      return true;
    }
    if (type == "select") {
      std::string& value = form_.values[index];
      value = CycleSelect(fields[index], value);
      // Selecting is the whole point of the field, so keep the cursor on it;
      // Tab moves on and Ctrl-R submits.
      form_.cursors[index] = value.size();
      return true;
    }
    if (type == "multiline" && editor_) {
      const std::string key =
          index < fields.size() ? fields[index].value("key", std::string{})
                                : std::string{};
      std::string error;
      const auto edited =
          editor_(form_.values[index], "spark-extension-" + key, error);
      if (edited) {
        form_.values[index] = *edited;
        form_.cursors[index] = edited->size();
        form_.message.clear();
      } else if (!error.empty()) {
        form_.message = error;
      }
      return true;
    }
    if (form_.field + 1 < count) {
      ++form_.field;
    } else {
      SubmitForm();
    }
    return true;
  }
  if (submit) {
    SubmitForm();
    return true;
  }

  std::string& value = form_.values[static_cast<std::size_t>(form_.field)];
  std::size_t& cursor = form_.cursors[static_cast<std::size_t>(form_.field)];

  const auto& form_fields = ArrayField(form_.doc, "fields");
  const nlohmann::json* current =
      form_.field < static_cast<int>(form_fields.size())
          ? &form_fields[static_cast<std::size_t>(form_.field)]
          : nullptr;
  const std::string current_type =
      current == nullptr ? std::string{}
                         : current->value("type", std::string{});
  // Markdown shortcuts for multi-line fields. Terminals cannot distinguish
  // Ctrl-I from Tab, so italic uses Ctrl-E (emphasis) instead.
  if (current_type == "multiline" && event.input().size() == 1) {
    MarkdownAction action = MarkdownAction::Bold;
    bool matched = true;
    switch (event.input()[0]) {
      case 2: action = MarkdownAction::Bold; break;      // Ctrl-B
      case 5: action = MarkdownAction::Italic; break;    // Ctrl-E
      case 12: action = MarkdownAction::Link; break;     // Ctrl-L
      case 20: action = MarkdownAction::Heading; break;  // Ctrl-T
      case 21: action = MarkdownAction::Bullet; break;   // Ctrl-U
      case 14: action = MarkdownAction::Numbered; break; // Ctrl-N
      case 17: action = MarkdownAction::Quote; break;    // Ctrl-Q
      case 7: action = MarkdownAction::Code; break;      // Ctrl-G
      default: matched = false; break;
    }
    if (matched) {
      const std::pair<std::size_t, std::size_t> word =
          MarkdownWordAt(value, cursor);
      MarkdownResult result = ApplyMarkdownAction(value, word.first,
                                                  word.second, action);
      value = std::move(result.text);
      cursor = std::min(result.selectionEnd, value.size());
      form_.message.clear();
      return true;
    }
  }

  if (event == ftxui::Event::Home) {
    cursor = 0;
    return true;
  }
  if (event == ftxui::Event::End) {
    cursor = value.size();
    return true;
  }
  if (event == ftxui::Event::ArrowLeft) {
    cursor = Utf8Prev(value, cursor);
    return true;
  }
  if (event == ftxui::Event::ArrowRight) {
    cursor = Utf8Next(value, cursor);
    return true;
  }
  if (event == ftxui::Event::Backspace) {
    if (cursor > 0) {
      const std::size_t previous = Utf8Prev(value, cursor);
      value.erase(previous, cursor - previous);
      cursor = previous;
    }
    return true;
  }
  if (event == ftxui::Event::Delete) {
    if (cursor < value.size()) {
      const std::size_t next = Utf8Next(value, cursor);
      value.erase(cursor, next - cursor);
    }
    return true;
  }
  if (current_type == "bool" && event.is_character() &&
      event.character() == " ") {
    value = value == "true" ? "false" : "true";
    return true;
  }
  if (current_type == "select") {
    if (event.is_character() && event.character() == " ") {
      value = CycleSelect(*current, value);
      cursor = value.size();
    }
    return true;
  }
  if (event.is_character()) {
    const std::string character = event.character();
    if (character.size() == 1 &&
        static_cast<unsigned char>(character[0]) >= 32 &&
        character[0] != 127) {
      value.insert(cursor, character);
      cursor += character.size();
    }
  }
  return true;
}

ftxui::Element ExtensionView::Render() {
  if (form_.active) return RenderForm();
  if (pages_.empty()) {
    return text(Tr("没有安装提供页面的扩展。",
                   "No extension provides pages.")) |
           ftxui::dim;
  }
  if (page_ < 0) return RenderPicker();

  if (loading_ && !view_.is_object()) {
    return text(Tr("加载中…", "Loading…")) | ftxui::center;
  }
  if (!error_.empty() && !view_.is_object()) return RenderError();

  const std::string type = ViewType();
  if (type == "list") return RenderList();
  if (type == "detail") return RenderDetail();
  if (type == "text") return RenderText();
  if (type == "error") return RenderError();
  return text(Tr("扩展没有返回可显示的视图。",
                 "The extension returned no renderable view.")) |
         ftxui::center;
}

ftxui::Element ExtensionView::RenderPicker() {
  Elements lines;
  lines.push_back(text(Tr("扩展页面", "Extension pages")) | bold);
  lines.push_back(separator());
  const int width = width_;
  for (int i = 0; i < static_cast<int>(pages_.size()); ++i) {
    const PluginPage& page = pages_[static_cast<std::size_t>(i)];
    const bool selected = i == pageSelected_;
    Element row = hbox({
        text(selected ? "▶ " : "  ") |
            color(selected ? ftxui::Color::Cyan : ftxui::Color::GrayDark),
        text(Ellipsize(LocalizedLabel(page.title, lang_), width)) |
            (selected ? bold : nothing),
    });
    if (selected) row = row | inverted;
    lines.push_back(row);
  }
  lines.push_back(separator());
  lines.push_back(text(Tr("↑↓ 选择   Enter 打开", "↑↓ select   Enter open")) |
                  ftxui::dim);
  return vbox(std::move(lines)) | border;
}

ftxui::Element ExtensionView::RenderList() {
  const auto& items = ArrayField(view_, "items");
  Elements lines;
  lines.push_back(hbox({
      text(view_.value("title", Tr("扩展", "Extension"))) | bold |
          ftxui::xflex_shrink,
      filler(),
      loading_ ? text(Tr("加载中…", "Loading…")) | color(ftxui::Color::Yellow)
               : text(""),
  }));
  lines.push_back(separator());

  const bool has_input =
      view_.is_object() && view_.contains("input") &&
      view_.at("input").is_object();
  if (has_input) {
    std::string label = Tr("搜索", "Search");
    if (view_.at("input").contains("label")) {
      const std::string localized =
          LocalizedLabel(view_.at("input").at("label"), lang_);
      if (!localized.empty()) label = localized;
    }
    Element row;
    if (editing_query_) {
      const std::size_t cursor = std::min(input_cursor_, input_.size());
      row = hbox({
          text(label + ": ") | bold,
          text(input_.substr(0, cursor)),
          text("▏") | color(ftxui::Color::Cyan),
          text(input_.substr(cursor)),
      });
    } else if (query_.empty()) {
      row = hbox({text(label + ": ") | bold,
                  text(Tr("按 / 输入关键词", "Press / to search")) |
                      ftxui::dim});
    } else {
      row = hbox({text(label + ": ") | bold, text(query_)});
    }
    lines.push_back(row);
    lines.push_back(separator());
  }

  if (items.empty()) {
    lines.push_back(text(Tr("暂无内容", "Nothing here yet")) | ftxui::dim);
  } else {
    Elements rows;
    const int width = width_;
    for (int i = 0; i < static_cast<int>(items.size()); ++i) {
      const nlohmann::json& entry = items[static_cast<std::size_t>(i)];
      const bool selected = i == selected_;
      const std::string badge = entry.value("badge", std::string{});
      const int reserved = 2 + DisplayWidth(badge) + (badge.empty() ? 0 : 2);
      const int title_width = std::max(8, width - reserved);

      Elements row;
      row.push_back(text(selected ? "▶ " : "  ") |
                    color(selected ? ftxui::Color::Cyan
                                   : ftxui::Color::GrayDark));
      row.push_back(text(Ellipsize(entry.value("title", std::string{}),
                                   title_width)) |
                    (selected ? bold : nothing) | ftxui::xflex_shrink);
      row.push_back(filler());
      if (!badge.empty()) {
        row.push_back(text(badge) | color(ftxui::Color::Yellow));
      }

      Element line = hbox(std::move(row));
      if (selected) line = line | inverted | ftxui::focus;
      rows.push_back(line);

      const std::string subtitle = entry.value("subtitle", std::string{});
      if (!subtitle.empty()) {
        rows.push_back(text("    " + Ellipsize(subtitle, std::max(
                                                         10, width - 4))) |
                       ftxui::dim);
      }
    }
    lines.push_back(vbox(std::move(rows)) | ftxui::yframe | ftxui::flex);
  }

  lines.push_back(separator());
  const std::vector<nlohmann::json> forms = FormsOf(view_);
  const bool has_form = !forms.empty();
  const bool has_more = !view_.value("next", std::string{}).empty();
  std::string hint =
      Tr("↑↓ 选择   Enter 打开", "↑↓ select   Enter open");
  if (has_form) hint += Tr("   e 新建", "   e new");
  for (std::size_t i = 1; i < forms.size(); ++i) {
    hint += "   " + std::to_string(i + 1) + " " +
            forms[i].value("title", Tr("表单", "Form"));
  }
  if (has_more) hint += Tr("   m 更多", "   m more");
  if (has_input) hint += Tr("   / 搜索", "   / search");
  hint += Tr("   r 刷新", "   r refresh");
  if (pages_.size() > 1) hint += Tr("   Esc 返回", "   Esc back");
  lines.push_back(text(hint) | ftxui::dim);
  return vbox(std::move(lines)) | border;
}

ftxui::Element ExtensionView::RenderDetail() {
  std::vector<std::string> lines;
  const nlohmann::json& meta = ArrayField(view_, "meta");
  for (const auto& entry : meta) {
    if (!entry.is_object()) continue;
    const std::string label = entry.value("label", std::string{});
    const std::string value = entry.value("value", std::string{});
    if (value.empty()) continue;
    lines.push_back(label.empty() ? value : label + ": " + value);
  }

  const nlohmann::json& tags = ArrayField(view_, "tags");
  if (!tags.empty()) {
    std::string line;
    for (const auto& tag : tags) {
      if (!tag.is_string()) continue;
      if (!line.empty()) line += " ";
      line += "#" + tag.get<std::string>();
    }
    if (!line.empty()) lines.push_back(line);
  }

  const nlohmann::json& body = ArrayField(view_, "body");
  // A one-time secret (TOTP key, recovery codes, a new token) never enters
  // meta/body: the extension puts it in `secret_text`, the user copies it
  // here, and it is gone as soon as the view is left. Never log this.
  const std::string secret = view_.value("secret_text", std::string{});
  std::size_t secret_begin = lines.size();
  std::size_t secret_end = lines.size();
  if (!secret.empty()) {
    lines.emplace_back();
    lines.push_back(Tr("⚠ 只显示一次，请立即保存（不会写日志）：",
                       "⚠ shown once — save it now (never logged):"));
    for (const auto& line : SplitLines(secret)) lines.push_back(line);
    secret_begin = secret_begin + 2;
    secret_end = lines.size();
  }

  if (!lines.empty() && !body.empty()) lines.emplace_back();
  for (const auto& block : body) {
    if (!block.is_object()) continue;
    const std::string kind = block.value("kind", std::string("text"));
    const std::string value = block.value("text", block.value("body",
                                                              std::string{}));
    if (kind == "heading" || kind == "title") {
      lines.emplace_back();
      lines.push_back(value);
      continue;
    }
    for (const auto& line : SplitLines(value)) lines.push_back(line);
  }

  const int height = std::max(3, rows_ - 8);
  Element title = hbox({
      text(view_.value("title", Tr("详情", "Details"))) | bold |
          ftxui::xflex_shrink,
      filler(),
      loading_ ? text(Tr("加载中…", "Loading…")) | color(ftxui::Color::Yellow)
               : text(""),
      text("  " + std::to_string(scroll_ + 1) + "/" +
           std::to_string(std::max<int>(1, static_cast<int>(lines.size())))) |
          ftxui::dim,
  });

  Elements out;
  out.push_back(title);
  out.push_back(separator());
  out.push_back(vbox(ScrollLines(lines, scroll_, height, secret_begin,
                                 secret_end)));
  out.push_back(separator());
  std::string hint = Tr("↑↓ 滚动   Esc 返回", "↑↓ scroll   Esc back");
  const std::vector<nlohmann::json> forms = FormsOf(view_);
  if (forms.size() == 1) {
    hint += Tr("   e ", "   e ") + forms[0].value("title", Tr("操作", "Action"));
  } else if (forms.size() > 1) {
    for (std::size_t i = 0; i < forms.size(); ++i) {
      hint += "   " + std::to_string(i + 1) + " " +
              forms[i].value("title", Tr("操作", "Action"));
    }
  }
  hint += Tr("   r 刷新", "   r refresh");
  out.push_back(text(hint) | ftxui::dim);
  return vbox(std::move(out)) | border;
}

ftxui::Element ExtensionView::RenderForm() {
  Elements lines;
  lines.push_back(text(form_.doc.value("title", Tr("填写表单", "Form"))) | bold);
  lines.push_back(separator());

  const auto& fields = ArrayField(form_.doc, "fields");
  const int width = width_;
  for (int i = 0; i < static_cast<int>(fields.size()); ++i) {
    const nlohmann::json& field = fields[static_cast<std::size_t>(i)];
    const std::string label = field.value("label", field.value(
                                                  "key", std::string{}));
    const bool required = field.value("required", false);
    const bool active = !form_.busy && form_.field == i;
    const std::string& value = form_.values[static_cast<std::size_t>(i)];
    const std::size_t cursor = std::min(
        form_.cursors[static_cast<std::size_t>(i)], value.size());

    Elements row;
    row.push_back(text(active ? "▶ " : "  ") |
                  color(active ? ftxui::Color::Cyan
                               : ftxui::Color::GrayDark));
    row.push_back(text(label + (required ? " *" : "")) | bold);
    row.push_back(text("  "));
    if (field.value("type", std::string("text")) == "bool") {
      const bool on = value == "true";
      row.push_back(text(on ? "[x] " + Tr("开", "on") : "[ ] " + Tr("关", "off")) |
                    color(on ? ftxui::Color::Green : ftxui::Color::GrayDark));
    } else if (field.value("type", std::string("text")) == "select") {
      row.push_back(text("◀ " + SelectLabel(field, value) + " ▶") |
                    color(active ? ftxui::Color::Cyan
                                 : ftxui::Color::GrayDark));
    } else if (active) {
      const std::size_t window =
          static_cast<std::size_t>(std::max(12, width - 8));
      std::size_t start = cursor > window ? cursor - window : 0;
      while (start > 0 &&
             (static_cast<unsigned char>(value[start]) & 0xC0) == 0x80) {
        --start;
      }
      std::string before = value.substr(start, cursor - start);
      std::string after = value.substr(cursor, window);
      if (start > 0) before = "…" + before;
      row.push_back(text(before));
      row.push_back(text("▏") | bold | color(ftxui::Color::Cyan));
      row.push_back(text(after));
    } else if (value.empty()) {
      row.push_back(text("—") | ftxui::dim);
    } else {
      row.push_back(text(Ellipsize(value, std::max(10, width - 8))) |
                    ftxui::dim);
    }
    row.push_back(filler());
    if (field.value("type", std::string("text")) == "multiline") {
      row.push_back(text(Tr(" 多行", " multi-line")) | ftxui::dim);
    }
    lines.push_back(hbox(std::move(row)));
  }

  if (fields.empty()) {
    lines.push_back(text(Tr("这个表单不需要输入。", "This form needs no input.")) |
                    ftxui::dim);
  }
  lines.push_back(separator());
  if (!form_.message.empty()) {
    lines.push_back(text(form_.message) | color(ftxui::Color::Yellow));
  }
  if (form_.busy) {
    lines.push_back(text(Tr("提交中…", "Submitting…")) |
                    color(ftxui::Color::Yellow));
  }
  const auto& form_fields = ArrayField(form_.doc, "fields");
  if (!form_.busy && form_.field >= 0 &&
      form_.field < static_cast<int>(form_fields.size()) &&
      form_fields[static_cast<std::size_t>(form_.field)]
              .value("type", std::string{}) == "multiline") {
    lines.push_back(
        text(Tr("Markdown: Ctrl-B 粗体  Ctrl-E 斜体  Ctrl-L 链接  Ctrl-T 标题  "
                "Ctrl-U 列表  Ctrl-N 编号  Ctrl-Q 引用  Ctrl-G 代码",
                "Markdown: Ctrl-B bold  Ctrl-E italic  Ctrl-L link  Ctrl-T "
                "heading  Ctrl-U bullet  Ctrl-N numbered  Ctrl-Q quote  "
                "Ctrl-G code")) |
        ftxui::dim);
  }
  lines.push_back(
      text(Tr("Tab / ↑↓ 切换字段   Enter 布尔切换或选择循环（多行打开编辑器），"
              "其余进入下一字段   Ctrl-R 提交   Esc 取消",
              "Tab / ↑↓ switch fields   Enter toggles a bool or cycles a "
              "select (multi-line opens an editor), otherwise next field   "
              "Ctrl-R submit   Esc cancel")) |
      ftxui::dim);
  return vbox(std::move(lines)) | border;
}

ftxui::Element ExtensionView::RenderText() {
  std::vector<std::string> lines;
  const std::string body =
      view_.value("text", view_.value("body", std::string{}));
  for (const auto& line : SplitLines(body)) lines.push_back(line);

  const int height = std::max(3, rows_ - 8);
  Elements out;
  out.push_back(text(view_.value("title", Tr("扩展", "Extension"))) | bold);
  out.push_back(separator());
  out.push_back(vbox(ScrollLines(lines, scroll_, height)));
  out.push_back(separator());
  out.push_back(text(Tr("↑↓ 滚动   Esc 返回   r 刷新",
                        "↑↓ scroll   Esc back   r refresh")) |
                ftxui::dim);
  return vbox(std::move(out)) | border;
}

ftxui::Element ExtensionView::RenderError() {
  Elements lines;
  lines.push_back(text(Tr("扩展出错", "Extension error")) | bold |
                  color(ftxui::Color::Red));
  lines.push_back(separator());
  lines.push_back(text(error_.empty()
                           ? view_.value("message", Tr("未知错误", "Unknown "
                                                                  "error"))
                           : error_) |
                  color(ftxui::Color::Red));
  lines.push_back(text(""));
  lines.push_back(text(Tr("r 重试   Esc 返回", "r retry   Esc back")) |
                  ftxui::dim);
  return vbox(std::move(lines)) | border;
}

}  // namespace spark
