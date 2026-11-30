#include "qt/widgets.h"

#include <QFrame>
#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QPalette>
#include <QScrollArea>
#include <QVBoxLayout>

#include "util.h"

namespace spark::qt {

QString Q(const std::string& text) { return QString::fromStdString(text); }

std::string S(const QString& text) { return text.toStdString(); }

QString LocalizedPluginLabel(const nlohmann::json& label,
                             const std::string& lang) {
  if (label.is_string()) return Q(label.get<std::string>());
  if (!label.is_object() || label.empty()) return {};
  const std::string tag = ToLower(Trim(lang));
  const std::string base = tag.substr(0, tag.find('-'));
  for (const std::string& key : {tag, base}) {
    if (!key.empty() && label.contains(key) && label.at(key).is_string()) {
      return Q(label.at(key).get<std::string>());
    }
  }
  for (const auto& [key, value] : label.items()) {
    (void)key;
    if (value.is_string()) return Q(value.get<std::string>());
  }
  return {};
}

QLabel* MakeLabel(const QString& text, bool wrap, bool selectable) {
  auto* label = new QLabel(text);
  label->setWordWrap(wrap);
  label->setAlignment(Qt::AlignLeft | Qt::AlignTop);
  label->setTextFormat(Qt::PlainText);
  if (selectable) {
    label->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                   Qt::TextSelectableByKeyboard);
  }
  return label;
}

QLabel* MakeDimLabel(const QString& text, bool wrap) {
  QLabel* label = MakeLabel(text, wrap, false);
  QPalette palette = label->palette();
  palette.setColor(QPalette::WindowText,
                   palette.color(QPalette::Disabled, QPalette::WindowText));
  label->setPalette(palette);
  return label;
}

QLabel* MakeHeading(const QString& text) {
  QLabel* label = MakeLabel(text);
  QFont font = label->font();
  font.setBold(true);
  font.setPointSizeF(font.pointSizeF() + 1.0);
  label->setFont(font);
  return label;
}

QLabel* MakeLabel(const std::string& text, bool wrap, bool selectable) {
  return MakeLabel(Q(text), wrap, selectable);
}

QLabel* MakeDimLabel(const std::string& text, bool wrap) {
  return MakeDimLabel(Q(text), wrap);
}

QLabel* MakeHeading(const std::string& text) { return MakeHeading(Q(text)); }

QWidget* MakeStatus(const QString& title, const QString& description,
                    QWidget* action) {
  auto* page = new QWidget;
  auto* layout = new QVBoxLayout(page);
  layout->setContentsMargins(24, 24, 24, 24);
  layout->setSpacing(12);
  layout->addStretch(1);

  QLabel* heading = MakeHeading(title);
  heading->setAlignment(Qt::AlignCenter);
  heading->setWordWrap(true);
  layout->addWidget(heading);

  if (!description.isEmpty()) {
    QLabel* body = MakeDimLabel(description, true);
    body->setAlignment(Qt::AlignCenter);
    layout->addWidget(body);
  }

  if (action != nullptr) {
    auto* row = new QHBoxLayout;
    row->addStretch(1);
    row->addWidget(action);
    row->addStretch(1);
    layout->addLayout(row);
  }
  layout->addStretch(1);
  return page;
}

QScrollArea* MakeScrolled(QWidget* child) {
  auto* scrolled = new QScrollArea;
  scrolled->setWidgetResizable(true);
  scrolled->setFrameShape(QFrame::NoFrame);
  scrolled->setWidget(child);
  return scrolled;
}

QWidget* MakeClamp(QWidget* child, int maximum) {
  auto* wrapper = new QWidget;
  auto* layout = new QHBoxLayout(wrapper);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->addStretch(1);
  child->setMaximumWidth(maximum);
  layout->addWidget(child, 0);
  layout->addStretch(1);
  return wrapper;
}

void ClearLayout(QLayout* layout) {
  if (layout == nullptr) return;
  while (QLayoutItem* item = layout->takeAt(0)) {
    if (QWidget* widget = item->widget()) widget->deleteLater();
    else if (QLayout* child = item->layout()) ClearLayout(child);
    delete item;
  }
}

}  // namespace spark::qt
