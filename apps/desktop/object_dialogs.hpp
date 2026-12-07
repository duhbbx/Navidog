#pragma once

#include "components.hpp"
#include "quesail/object_management.hpp"

class QLabel;
class QStandardItemModel;
class SqlReadOnlyView;
namespace quesail::ui {
class ObjectDetailsDialog final : public Dialog {
public:
    ObjectDetailsDialog(const ConnectionProfile&, const CatalogNode&, QWidget* parent);
    void showDetails(const CatalogObjectDetails&);
private:
    bool namespaceDetails_;
    QString objectName_;
    QStandardItemModel* properties_;
    SqlReadOnlyView* sql_;
    QLabel* status_;
};
using ObjectDropFinished = std::function<void(const CatalogObjectChangeResult&)>;
bool confirmObjectDrop(QWidget* parent, const ConnectionProfile&, const CatalogNode&, CatalogObjectChange,
                       const QString& sql, std::function<bool(ObjectDropFinished)> submit = {});
std::optional<QString> chooseObjectName(QWidget* parent, const ConnectionProfile&, const CatalogNode&);
bool confirmObjectBatchDrop(QWidget* parent, DatabaseKind, int count, bool cascade, const QStringList& sql);
}
