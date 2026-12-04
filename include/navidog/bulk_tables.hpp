#pragma once

#include "catalog.hpp"
#include "background_tasks.hpp"

namespace navidog {
enum class BulkTableAction { DeleteRows, Truncate, Drop };
struct BulkReference {
    CatalogNode child, parent;
    QString name, definition;
    bool deferrable = false, enabled = true, validated = true;
};
struct BulkTableInventory {
    QVector<CatalogNode> tables;
    QVector<BulkReference> references;
    QStringList blockers;
};
struct BulkTablePlan {
    BulkTableAction action = BulkTableAction::DeleteRows;
    QStringList statements, notes, blockers;
    QString transaction;
    QStringList beforeTransaction, restore;
    QVector<QStringList> affected, dependencyProof;
    QVector<QPair<QString,QString>> temporaryConstraints, sessionExternalConstraints;
    QStringList tables;
};
struct BulkTableResult {
    QStringList completed, constraintChanges;
    QString error;
    bool cancelled = false, rolledBack = false, uncertain = false;
};

bool supportsBulkTables(DatabaseKind, const QString& kind);
bool supportsBulkTruncate(DatabaseKind);
BulkTableInventory inspectBulkTables(const ConnectionProfile&, const CatalogNode&, const Cancellation&);
BulkTablePlan planBulkTables(const ConnectionProfile&, const BulkTableInventory&, BulkTableAction);
BulkTableResult executeBulkTablePlan(const ConnectionProfile&, const CatalogNode&, const BulkTablePlan&, const TaskContext&);
}
Q_DECLARE_METATYPE(navidog::BulkTableResult)
