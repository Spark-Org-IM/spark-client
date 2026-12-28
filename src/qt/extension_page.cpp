#include "qt/extension_page.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QFont>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextCursor>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <set>
#include <utility>
#include <vector>

#include "markdown.h"
#include "qt/async.h"
#include "qt/widgets.h"
#include "util.h"

namespace spark::qt {
namespace {

constexpr int kViewWidth = 96;

const nlohmann::json& ArrayField(const nlohmann::json& doc,
                                 const char* key) {
  static const nlohmann::json kEmpty = nlohmann::json::array();
  if (!doc.is_object() || !doc.contains(key)) return kEmpty;
  const nlohmann::json& value = doc.at(key);
  return value.is_array() ? value : kEmpty;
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

std::string ReadInput(QWidget* widget) {
  if (auto* check = qobject_cast<QCheckBox*>(widget)) {
    return check->isChecked() ? "true" : "false";
  }
  if (auto* combo = qobject_cast<QComboBox*>(widget)) {
    return S(combo->currentData().toString());
  }
  if (auto* multi = qobject_cast<QPlainTextEdit*>(widget)) {
    return S(multi->toPlainText());
  }
  if (auto* line = qobject_cast<QLineEdit*>(widget)) return S(line->text());
  return {};
}

QPushButton* MakeButton(const QString& label) {
  auto* button = new QPushButton(label);
  button->setCursor(Qt::PointingHandCursor);
  return button;
}

QPushButton* MakeButton(const std::string& label) {
  return MakeButton(Q(label));
}

// Applies a Markdown toolbar action to the current selection (or caret) of a
// QPlainTextEdit. Qt cursor positions are UTF-16 code units while the shared
// helper works on UTF-8 bytes, so translate both ways at UTF-8 boundaries.
void ApplyMarkdownToPlainTextEdit(QPlainTextEdit* edit, MarkdownAction action) {
  if (edit == nullptr) return;
  const QString text = edit->toPlainText();
  const QByteArray utf8 = text.toUtf8();
  const QTextCursor cursor = edit->textCursor();
  const int start = cursor.selectionStart();
  const int end = cursor.selectionEnd();
  const auto utf16_to_byte = [&text](int pos) -> std::size_t {
    const QString prefix = text.left(std::max(0, pos));
    return static_cast<std::size_t>(prefix.toUtf8().size());
  };
  const MarkdownResult result = ApplyMarkdownAction(
      std::string(utf8.constData(), static_cast<std::size_t>(utf8.size())),
      utf16_to_byte(start), utf16_to_byte(end), action);
  const auto byte_to_utf16 = [&result](std::size_t offset) -> int {
    const int clamped = static_cast<int>(
        std::min(offset, result.text.size()));
    return QString::fromUtf8(result.text.data(), clamped).size();
  };
  const QString updated = QString::fromUtf8(
      result.text.data(), static_cast<int>(result.text.size()));
  edit->setPlainText(updated);
  QTextCursor next(edit->document());
  next.setPosition(byte_to_utf16(result.selectionStart));
  next.setPosition(byte_to_utf16(result.selectionEnd),
                   QTextCursor::KeepAnchor);
  edit->setTextCursor(next);
  edit->ensureCursorVisible();
  edit->setFocus();
}

QWidget* MakeMarkdownToolbar(QPlainTextEdit* edit, const PageContext& ctx) {
  auto* bar = new QWidget;
  auto* layout = new QHBoxLayout(bar);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(4);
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
  const auto action_label = [&ctx](MarkdownAction action) {
    switch (action) {
      case MarkdownAction::Bold: return T(ctx, "粗体", "Bold");
      case MarkdownAction::Italic: return T(ctx, "斜体", "Italic");
      case MarkdownAction::Link: return T(ctx, "链接", "Link");
      case MarkdownAction::Heading: return T(ctx, "标题", "Heading");
      case MarkdownAction::Bullet: return T(ctx, "无序列表", "Bullet list");
      case MarkdownAction::Numbered:
        return T(ctx, "有序列表", "Numbered list");
      case MarkdownAction::Quote: return T(ctx, "引用", "Quote");
      case MarkdownAction::Code: return T(ctx, "代码", "Code");
    }
    return std::string();
  };
  for (const Spec& spec : kSpecs) {
    const std::string tooltip = action_label(spec.action);
    const QString label = spec.action == MarkdownAction::Link
                              ? Q(tooltip)
                              : Q(spec.label);
    auto* button = new QPushButton(label);
    button->setCursor(Qt::PointingHandCursor);
    button->setToolTip(Q(tooltip));
    QObject::connect(button, &QPushButton::clicked, edit,
                     [edit, action = spec.action] {
                       ApplyMarkdownToPlainTextEdit(edit, action);
                     });
    layout->addWidget(button);
  }
  layout->addStretch(1);
  return bar;
}

}  // namespace

ExtensionPage::ExtensionPage(PageContext ctx, PluginPage page)
    : ctx_(std::move(ctx)),
      plugin_id_(std::move(page.pluginId)),
      id_(std::move(page.id)),
      icon_(page.icon) {
  title_ = S(LocalizedPluginLabel(page.title, ctx_.lang));
  if (title_.empty()) title_ = id_;
}

QWidget* ExtensionPage::Widget() {
  if (root_ == nullptr) Build();
  return root_;
}

void ExtensionPage::Build() {
  root_ = new QStackedWidget;

  status_ = new QWidget;
  auto* status_layout = new QVBoxLayout(status_);
  status_layout->setContentsMargins(24, 24, 24, 24);
  status_layout->addStretch(1);
  status_title_ = MakeHeading(Q(""));
  status_title_->setAlignment(Qt::AlignCenter);
  status_title_->setWordWrap(true);
  status_layout->addWidget(status_title_);
  status_body_ = MakeDimLabel(Q(""), true);
  status_body_->setAlignment(Qt::AlignCenter);
  status_layout->addWidget(status_body_);
  status_actions_ = new QHBoxLayout;
  status_actions_->addStretch(1);
  status_actions_->addStretch(1);
  status_layout->addLayout(status_actions_);
  status_layout->addStretch(1);
  root_->addWidget(status_);

  content_ = new QWidget;
  content_layout_ = new QVBoxLayout(content_);
  content_layout_->setContentsMargins(18, 18, 18, 24);
  content_layout_->setSpacing(12);
  scroller_ = MakeScrolled(content_);
  root_->addWidget(scroller_);

  ShowStatus(T(ctx_, "加载中…", "Loading…"), "");
}

void ExtensionPage::OnShown() {
  if (!loaded_ && !loading_) Load({}, {});
}

void ExtensionPage::Refresh() { Load(item_, {}); }

void ExtensionPage::OpenItemId(const std::string& id) {
  if (id.empty()) return;
  item_ = id;
  Load(id, {});
}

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
        QPushButton* retry = MakeButton(T(ctx_, "重试", "Retry"));
        retry->setMaximumWidth(160);
        connect(retry, &QPushButton::clicked, this,
                [this] { Load(item_, {}); });
        ShowStatus(T(ctx_, "扩展出错", "Extension error"), message, retry);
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

void ExtensionPage::ShowStatus(const std::string& title,
                               const std::string& description,
                               QWidget* action) {
  status_title_->setText(Q(title));
  status_body_->setText(Q(description));
  while (QLayoutItem* item = status_actions_->takeAt(0)) {
    if (QWidget* widget = item->widget()) widget->deleteLater();
    delete item;
  }
  status_actions_->addStretch(1);
  if (action != nullptr) status_actions_->addWidget(action);
  status_actions_->addStretch(1);
  root_->setCurrentWidget(status_);
}

void ExtensionPage::RenderView() {
  ClearLayout(content_layout_);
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
    ShowStatus(T(ctx_, "没有可显示的视图", "Nothing to show"),
               T(ctx_, "扩展没有返回页面内容。",
                  "The extension returned no content."));
    return;
  }
  root_->setCurrentWidget(scroller_);
}

void ExtensionPage::RenderList() {
  const auto& items = ArrayField(view_, "items");

  auto* header = new QHBoxLayout;
  QLabel* heading =
      MakeLabel(Q(view_.value("title", title_)), true, false);
  QFont font = heading->font();
  font.setBold(true);
  font.setPointSizeF(font.pointSizeF() + 4.0);
  heading->setFont(font);
  header->addWidget(heading, 1);
  QPushButton* refresh = MakeButton(T(ctx_, "刷新", "Refresh"));
  connect(refresh, &QPushButton::clicked, this,
          [this] { Load(item_, {}); });
  header->addWidget(refresh, 0, Qt::AlignTop);
  content_layout_->addLayout(header);

  if (view_.is_object() && view_.contains("input") &&
      view_.at("input").is_object()) {
    const nlohmann::json& input = view_.at("input");
    std::string label = T(ctx_, "搜索", "Search");
    if (input.contains("label")) {
      const QString localized = LocalizedPluginLabel(input.at("label"), ctx_.lang);
      if (!localized.isEmpty()) label = S(localized);
    }
    auto* search = new QLineEdit(Q(query_));
    search->setPlaceholderText(Q(label));
    search->setClearButtonEnabled(true);
    connect(search, &QLineEdit::returnPressed, this, [this, search] {
      query_ = S(search->text());
      item_.clear();
      next_.clear();
      Load({}, {});
    });
    content_layout_->addWidget(search);
  }

  if (items.empty()) {
    content_layout_->addWidget(
        MakeDimLabel(T(ctx_, "暂无内容", "Nothing here yet"), false));
  } else {
    auto* list = new QListWidget;
    list->setAlternatingRowColors(true);
    for (const auto& entry : items) {
      if (!entry.is_object()) continue;
      std::string subtitle = entry.value("subtitle", std::string{});
      const std::string badge = entry.value("badge", std::string{});
      if (!badge.empty()) {
        if (!subtitle.empty()) subtitle += " · ";
        subtitle += badge;
      }
      QString text = Q(entry.value("title", std::string{}));
      if (!subtitle.empty()) text += "\n" + Q(subtitle);
      auto* item = new QListWidgetItem(text, list);
      item->setData(Qt::UserRole, Q(entry.value("id", std::string{})));
    }
    list->setMaximumHeight(420);
    connect(list, &QListWidget::itemClicked, this,
            [this, list](QListWidgetItem* item) {
              if (item == nullptr) return;
              const std::string id = S(item->data(Qt::UserRole).toString());
              if (!id.empty()) {
                item_.clear();
                Load(id, {});
              }
            });
    content_layout_->addWidget(list);
  }

  if (!view_.value("next", std::string{}).empty()) {
    QPushButton* more = MakeButton(T(ctx_, "加载更多", "Load more"));
    connect(more, &QPushButton::clicked, this, [this] {
      const std::string next = view_.value("next", std::string{});
      if (!next.empty()) Load({}, next);
    });
    content_layout_->addWidget(more, 0, Qt::AlignCenter);
  }

  const std::string pgp_key =
      view_.is_object() ? view_.value("pgp_key", std::string{})
                        : std::string{};
  if (!pgp_key.empty()) {
    QPushButton* import = MakeButton(T(ctx_, "导入 PGP 公钥", "Import PGP key"));
    connect(import, &QPushButton::clicked, this, [this] {
      const std::string key =
          view_.is_object() ? view_.value("pgp_key", std::string{})
                            : std::string{};
      if (key.empty()) return;
      if (ctx_.toast) {
        ctx_.toast(ImportPgpKey(key)
                       ? T(ctx_, "已导入 PGP 公钥", "PGP public key imported")
                       : T(ctx_, "导入失败，请检查 gpg",
                           "Import failed; check gpg"));
      }
    });
    content_layout_->addWidget(import, 0, Qt::AlignLeft);
  }

  for (const nlohmann::json& form : FormsOf(view_)) {
    QPushButton* compose = MakeButton(
        LocalizedPluginLabel(form.value("title", nlohmann::json{}),
                             ctx_.lang));
    if (compose->text().isEmpty()) {
      compose->setText(Q(T(ctx_, "新建", "New")));
    }
    const nlohmann::json captured = form;
    connect(compose, &QPushButton::clicked, this, [this, captured] {
      form_ = captured;
      ClearLayout(content_layout_);
      RenderForm();
    });
    content_layout_->addWidget(compose, 0, Qt::AlignCenter);
  }

  content_layout_->addStretch(1);
}

void ExtensionPage::RenderDetail() {
  auto* header = new QHBoxLayout;
  QPushButton* back = MakeButton(T(ctx_, "‹ 返回", "‹ Back"));
  connect(back, &QPushButton::clicked, this, [this] {
    form_ = nlohmann::json();
    entries_.clear();
    form_busy_ = false;
    submit_button_ = nullptr;
    const std::string back_item =
        view_.is_object() ? view_.value("back_item", std::string{})
                          : std::string{};
    if (!back_item.empty() && back_item != item_) {
      Load(back_item, {});
      return;
    }
    if (!item_.empty()) {
      item_.clear();
      Load({}, {});
      return;
    }
    RenderView();
  });
  header->addWidget(back, 0, Qt::AlignTop);

  QLabel* heading = MakeLabel(Q(view_.value("title", title_)), true);
  QFont font = heading->font();
  font.setBold(true);
  font.setPointSizeF(font.pointSizeF() + 4.0);
  heading->setFont(font);
  header->addWidget(heading, 1);
  QPushButton* refresh = MakeButton(T(ctx_, "刷新", "Refresh"));
  connect(refresh, &QPushButton::clicked, this,
          [this] { Load(item_, {}); });
  header->addWidget(refresh, 0, Qt::AlignTop);
  content_layout_->addLayout(header);

  const auto& meta = ArrayField(view_, "meta");
  if (!meta.empty()) {
    auto* frame = new QWidget;
    auto* form = new QFormLayout(frame);
    form->setContentsMargins(12, 12, 12, 12);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    for (const auto& entry : meta) {
      if (!entry.is_object()) continue;
      const std::string value = entry.value("value", std::string{});
      if (value.empty()) continue;
      auto* value_label = MakeLabel(Q(value), true, true);
      form->addRow(Q(entry.value("label", std::string{})), value_label);
    }
    content_layout_->addWidget(frame);
  }

  const auto& tags = ArrayField(view_, "tags");
  if (!tags.empty()) {
    std::string line;
    for (const auto& tag : tags) {
      if (!tag.is_string()) continue;
      if (!line.empty()) line += "  ";
      line += "#" + tag.get<std::string>();
    }
    content_layout_->addWidget(MakeDimLabel(Q(line), true));
  }

  // A one-time secret (TOTP key, recovery codes, a new token) never enters
  // meta/body: the extension puts it in `secret_text`, the user copies it
  // here, and it is gone as soon as the view is left. Never log this.
  const std::string secret =
      view_.is_object() ? view_.value("secret_text", std::string{})
                        : std::string{};
  if (!secret.empty()) {
    auto* box = new QWidget;
    auto* layout = new QVBoxLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(MakeLabel(
        T(ctx_, "⚠ 只显示一次，请立即保存（不会写日志）：",
           "⚠ shown once — save it now (never logged):"),
        true, true));
    auto* value = new QPlainTextEdit(Q(secret));
    value->setReadOnly(true);
    value->setLineWrapMode(QPlainTextEdit::NoWrap);
    value->setFont(QFont("monospace"));
    value->setMinimumHeight(64);
    layout->addWidget(value);
    content_layout_->addWidget(box);
  }

  for (const auto& block : ArrayField(view_, "body")) {
    if (!block.is_object()) continue;
    const std::string kind = block.value("kind", std::string("text"));
    const std::string text =
        block.value("text", block.value("body", std::string{}));
    if (text.empty()) continue;
    content_layout_->addWidget(kind == "heading" ? MakeHeading(Q(text))
                                                 : MakeLabel(Q(text), true, true));
  }

  const std::string link =
      view_.is_object() ? view_.value("url", std::string{}) : std::string{};
  if (!link.empty()) {
    QPushButton* open = MakeButton(T(ctx_, "打开链接", "Open link"));
    connect(open, &QPushButton::clicked, this, [this, link] {
      if (!QDesktopServices::openUrl(QUrl(Q(link)))) {
        if (ctx_.toast) {
          ctx_.toast(T(ctx_, "无法打开链接", "Could not open the link"));
        }
      }
    });
    content_layout_->addWidget(open, 0, Qt::AlignLeft);
  }

  const std::string pgp_key =
      view_.is_object() ? view_.value("pgp_key", std::string{})
                        : std::string{};
  if (!pgp_key.empty()) {
    QPushButton* import = MakeButton(T(ctx_, "导入 PGP 公钥", "Import PGP key"));
    connect(import, &QPushButton::clicked, this, [this] {
      const std::string key =
          view_.is_object() ? view_.value("pgp_key", std::string{})
                            : std::string{};
      if (key.empty()) return;
      if (ctx_.toast) {
        ctx_.toast(ImportPgpKey(key)
                       ? T(ctx_, "已导入 PGP 公钥", "PGP public key imported")
                       : T(ctx_, "导入失败，请检查 gpg",
                           "Import failed; check gpg"));
      }
    });
    content_layout_->addWidget(import, 0, Qt::AlignLeft);
  }

  for (const nlohmann::json& form : FormsOf(view_)) {
    QPushButton* reply = MakeButton(
        LocalizedPluginLabel(form.value("title", nlohmann::json{}),
                             ctx_.lang));
    if (reply->text().isEmpty()) {
      reply->setText(Q(T(ctx_, "回复", "Reply")));
    }
    const nlohmann::json captured = form;
    connect(reply, &QPushButton::clicked, this, [this, captured] {
      form_ = captured;
      ClearLayout(content_layout_);
      RenderForm();
    });
    content_layout_->addWidget(reply, 0, Qt::AlignLeft);
  }

  content_layout_->addStretch(1);
}

void ExtensionPage::RenderText() {
  QLabel* heading = MakeLabel(Q(view_.value("title", title_)), true);
  QFont font = heading->font();
  font.setBold(true);
  font.setPointSizeF(font.pointSizeF() + 4.0);
  heading->setFont(font);
  content_layout_->addWidget(heading);
  const std::string body =
      view_.value("text", view_.value("body", std::string{}));
  content_layout_->addWidget(MakeLabel(Q(body), true, true));
  content_layout_->addStretch(1);
}

void ExtensionPage::RenderForm() {
  if (!form_.is_object()) form_ = view_.value("form", nlohmann::json::object());
  entries_.clear();

  const std::string title =
      form_.value("title", T(ctx_, "填写表单", "Fill in form"));
  content_layout_->addWidget(MakeHeading(Q(title)));

  for (const auto& field : ArrayField(form_, "fields")) {
    if (!field.is_object()) continue;
    const std::string label =
        field.value("label", field.value("key", std::string{}));
    const bool required = field.value("required", false);
    const std::string type = field.value("type", std::string("text"));

    QWidget* input = nullptr;
    if (type == "bool") {
      auto* check = new QCheckBox(Q(label + (required ? " *" : "")));
      check->setChecked(field.value("initial", std::string{}) == "true");
      input = check;
    } else if (type == "select") {
      content_layout_->addWidget(
          MakeLabel(Q(label + (required ? " *" : "")), false));
      auto* combo = new QComboBox;
      const std::string initial = field.value("initial", std::string{});
      int selected = 0;
      for (const auto& option : ArrayField(field, "options")) {
        if (!option.is_object()) continue;
        const std::string value = option.value("value", std::string{});
        combo->addItem(Q(option.value("label", value)), Q(value));
        if (value == initial) selected = combo->count() - 1;
      }
      combo->setCurrentIndex(selected);
      input = combo;
    } else {
      content_layout_->addWidget(
          MakeLabel(Q(label + (required ? " *" : "")), false));
      if (type == "multiline") {
        auto* text = new QPlainTextEdit;
        text->setPlaceholderText(Q(label));
        text->setPlainText(Q(field.value("initial", std::string{})));
        text->setMinimumHeight(140);
        auto* container = new QWidget;
        auto* container_layout = new QVBoxLayout(container);
        container_layout->setContentsMargins(0, 0, 0, 0);
        container_layout->setSpacing(4);
        container_layout->addWidget(MakeMarkdownToolbar(text, ctx_));
        container_layout->addWidget(text);
        entries_.push_back(text);
        content_layout_->addWidget(container);
        continue;
      } else {
        auto* line = new QLineEdit(Q(field.value("initial", std::string{})));
        line->setPlaceholderText(Q(label));
        input = line;
      }
    }
    entries_.push_back(input);
    content_layout_->addWidget(input);
  }

  auto* actions = new QHBoxLayout;
  QPushButton* submit = MakeButton(T(ctx_, "提交", "Submit"));
  submit_button_ = submit;
  connect(submit, &QPushButton::clicked, this, [this] { SubmitForm(); });
  actions->addWidget(submit);
  QPushButton* cancel = MakeButton(T(ctx_, "取消", "Cancel"));
  connect(cancel, &QPushButton::clicked, this, [this] {
    form_ = nlohmann::json();
    entries_.clear();
    form_busy_ = false;
    submit_button_ = nullptr;
    if (!item_.empty()) {
      Load(item_, {});
      return;
    }
    Load({}, {});
  });
  actions->addWidget(cancel);
  actions->addStretch(1);
  content_layout_->addLayout(actions);
  content_layout_->addStretch(1);
}

void ExtensionPage::SubmitForm() {
  if (form_busy_) return;
  const auto& fields = ArrayField(form_, "fields");
  nlohmann::json values = nlohmann::json::object();
  for (std::size_t i = 0; i < fields.size() && i < entries_.size(); ++i) {
    const std::string key = fields[i].value("key", std::string{});
    if (key.empty()) continue;
    const std::string value = Trim(ReadInput(entries_[i]));
    if (fields[i].value("required", false) && value.empty()) {
      if (ctx_.toast) ctx_.toast(T(ctx_, "请填写: ", "Required: ") + key);
      return;
    }
    values[key] = value;
  }

  nlohmann::json document = form_;
  document["values"] = std::move(values);

  form_busy_ = true;
  if (submit_button_ != nullptr) submit_button_->setEnabled(false);
  const std::string pluginId = plugin_id_;
  const int generation = ++generation_;
  ctx_.worker->Submit([this, generation, pluginId, document] {
    nlohmann::json view;
    std::string message;
    std::string error;
    const bool ok =
        ctx_.plugins->Submit(pluginId, document, view, message, error);
    PostToMainThread([this, generation, ok, view, message, error] {
      if (generation != generation_) return;
      if (!ok) {
        // Keep the form editable and allow a retry after a failed submit.
        form_busy_ = false;
        if (submit_button_ != nullptr) submit_button_->setEnabled(true);
        if (ctx_.toast) ctx_.toast(error);
        return;
      }
      // On success the view (or reload) replaces the form; leave the button
      // disabled until RenderView discards it.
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

bool ExtensionPage::HandlePlainKey(const std::string& key) {
  if (!view_.is_object() || !view_.contains("shortcuts") ||
      !view_.at("shortcuts").is_array()) {
    return false;
  }
  for (const auto& entry : view_.at("shortcuts")) {
    if (!entry.is_object()) continue;
    if (entry.value("key", std::string{}) != key) continue;
    const std::string id = entry.value("id", std::string{});
    if (!id.empty()) {
      RunPageShortcut(id);
      return true;
    }
  }
  return false;
}

void ExtensionPage::RunPageShortcut(const std::string& id) {
  nlohmann::json context = {{"page", id_}};
  if (!item_.empty()) context["item"] = item_;
  const std::string pluginId = plugin_id_;
  ctx_.worker->Submit([this, pluginId, id, context] {
    nlohmann::json result;
    std::string error;
    const bool ok = ctx_.plugins->RunShortcut(
        "shortcut:" + pluginId + ":" + id, context, result, error);
    PostToMainThread([this, ok, result, error] {
      if (!ok) {
        if (ctx_.toast) ctx_.toast(error);
        return;
      }
      const std::string message = result.value("message", std::string{});
      if (!message.empty() && ctx_.toast) ctx_.toast(message);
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

}  // namespace spark::qt
