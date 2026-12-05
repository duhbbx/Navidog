#pragma once

#include "object_management.hpp"

namespace navidog {
enum class CqlColumnRole { Regular, Static, PartitionKey, ClusteringAsc, ClusteringDesc };
enum class CqlTableAction { Create, EditOptions, AddColumn, DropColumn, RenameKeyColumn };

struct CqlColumnDraft {
    QString name, type;
    CqlColumnRole role = CqlColumnRole::Regular;
};

struct CqlTableOptions {
    QString comment;
    int ttl = 0, gcGraceSeconds = 864000;
};

struct CqlTableRequest {
    CqlTableAction action = CqlTableAction::Create;
    QString name;
    QVector<CqlColumnDraft> columns;
    std::optional<CqlTableOptions> options, previousOptions;
    CatalogNode selectedColumn;
    QString confirmation;
};

bool supportsCqlTableAction(DatabaseKind, const CatalogNode&, CqlTableAction);
QString cqlTableSql(const ConnectionProfile&, const CatalogNode&, const CqlTableRequest&);
CatalogObjectChangeResult applyCqlTable(const ConnectionProfile&, const CatalogNode&, const CqlTableRequest&,
                                        const Cancellation&);
}
