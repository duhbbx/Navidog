#pragma once
#include <QString>
#include <Qt>
#include <functional>
class QMenu;
class QModelIndex;
class QTableView;
namespace quesail::ui {
class ObjectGrid;
// Read-only query grids share native cell inspection, menus and bounded copy.
void configureResultGrid(ObjectGrid*, std::function<void(QMenu&, const QModelIndex&)> = {});
// Both browse and edit grids use the same presentation controls.
void retainResultColumnVisibility(QTableView&);
void editResultColumns(QTableView&);
void jumpToResultColumn(QTableView&);
// Throws before expanding very large selections; does not touch the clipboard.
QString resultSelectionText(QTableView*,bool includeHeaders=false,int valueRole=Qt::UserRole);
}
