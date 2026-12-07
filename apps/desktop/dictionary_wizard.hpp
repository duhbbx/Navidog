#pragma once
#include "quesail/catalog.hpp"
#include <functional>
#include <optional>

class QWidget;
namespace quesail::ui {
void showDictionaryWizard(QWidget* parent, const QVector<ConnectionProfile>& profiles, const QString& profile,
                          const CatalogNode&, const QString& storePath,
                          std::function<std::optional<ConnectionProfile>(const QString&, const CatalogNode&)>,
                          std::function<QVector<CatalogNode>(const QString&)>);
}
