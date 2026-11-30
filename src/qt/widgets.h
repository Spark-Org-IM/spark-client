#pragma once

#include <QLabel>
#include <QLayout>
#include <QScrollArea>
#include <QString>
#include <QWidget>

#include <string>

#include <nlohmann/json.hpp>

namespace spark::qt {

// Qt equivalents of the small helper set the GTK frontend uses. They stick to
// the platform widget style instead of shipping a custom theme.
QString Q(const std::string& text);
std::string S(const QString& text);

// Picks a label from a plugin-provided {"zh-cn":"..","en-us":".."} object.
QString LocalizedPluginLabel(const nlohmann::json& label,
                             const std::string& lang);

QLabel* MakeLabel(const QString& text, bool wrap = false,
                  bool selectable = false);
QLabel* MakeDimLabel(const QString& text, bool wrap = false);
QLabel* MakeHeading(const QString& text);
// Convenience overloads so callers can pass core strings (Tr/T results)
// without wrapping every call in Q().
QLabel* MakeLabel(const std::string& text, bool wrap = false,
                  bool selectable = false);
QLabel* MakeDimLabel(const std::string& text, bool wrap = false);
QLabel* MakeHeading(const std::string& text);

// A centered "icon-less" status area: a bold title, a dim description and an
// optional action widget below it.
QWidget* MakeStatus(const QString& title, const QString& description,
                    QWidget* action = nullptr);

QScrollArea* MakeScrolled(QWidget* child);
// Caps the content width on wide windows, like libadwaita's AdwClamp.
QWidget* MakeClamp(QWidget* child, int maximum = 760);

void ClearLayout(QLayout* layout);

}  // namespace spark::qt
