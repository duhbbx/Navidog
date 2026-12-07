#pragma once

#include "navidog/object_management.hpp"

namespace navidog {
enum class TablespaceFamily { Unsupported, PostgreSql, Yugabyte, Oracle, MySql, Dameng, Db2, MariaDb, OceanBaseOracle, YashanDb, OceanBaseMySql, GoldenDb, GBase8a };
enum class Db2TablespaceType { Regular, Large, UserTemporary };
enum class IndexStorageKind { Index, Partition, Subpartition };
enum class TablespaceAction {
    Create, Rename, SetOwner, SetComment, Drop, Online, Offline, ReadOnly, ReadWrite,
    AddFile, Encrypt, Decrypt, DropWithContents, ConfigureFileGrowth, SetDatabaseDefault,
    SetLogging, SetForceLogging, ResizeFile, DropFile, SetDatabaseTemporaryDefault, MoveIndex, RenameFile, SetFileLimit, Shrink,
    SetAutoExtendSize, SetReplicaPlacement, SetReadReplicaPlacement, SetPlannerCost, ResizeMaxSize,
    ConfigureDb2Growth, SetDb2Prefetch
};
struct TablespaceRequest {
    TablespaceAction action = TablespaceAction::Create;
    QString name, location, owner, comment, encryption;
    QString replicaPlacement, readReplicaPlacement;
    QString plannerOption, plannerValue, maxSize;
    QString db2IncreaseSize;
    QString segmentLocations;
    int sizeMiB = 64;
    bool temporary = false, bigfile = false, relative = false;
    Db2TablespaceType db2Type = Db2TablespaceType::Regular;
    QString fileIdentity, newFilePath, expectedDefault, expectedDatabase, confirmation;
    int fileLimit = 0;
    QString indexOwner, indexIdentity, indexSegment, expectedIndexTablespace, indexDefinition;
    IndexStorageKind indexStorageKind = IndexStorageKind::Index;
    bool autoExtend = false, enableSetting = false;
    int growthStepKiB = 1024, growthLimitMiB = 128;
};

struct Db2TablePlacement {
    QString identity, data, indexes, longData;
    bool operator==(const Db2TablePlacement& other) const {
        return identity == other.identity && data == other.data && indexes == other.indexes && longData == other.longData;
    }
};
struct Db2TableMoveState {
    Db2TablePlacement placement;
    QVector<CatalogNode> destinations;
    QString status, original, unavailable, error;
};
struct Db2TableMoveRequest {
    Db2TablePlacement expected;
    CatalogNode data, indexes, longData;
    bool keepOriginal = true;
};
struct Db2TableMoveResult {
    QString error, original;
    bool applied = false, submitted = false;
};

constexpr bool supportsDatabaseTablespaceMove(DatabaseKind kind) {
    return usesPostgresCatalogDdl(kind) || kind == DatabaseKind::YugabyteDb || usesPostgresJdbcBindings(kind) ||
           kind == DatabaseKind::OceanBase || kind==DatabaseKind::GBase8a;
}
bool supportsOceanBaseMySqlDefaultTablespace(const QString& serverVersion);
bool oceanBaseCommunityTablespaceDdlUnavailable(Database&, const Cancellation&);
ConnectionProfile databaseTablespaceAdmin(ConnectionProfile, const CatalogNode&);
CatalogObjectDetails readDatabaseTablespaceSettings(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
TablespaceFamily tablespaceFamily(DatabaseKind);
bool oceanBaseTablespaceDdlLimited(const ConnectionProfile&, const CatalogNode&);
QVector<TablespaceAction> tablespaceActions(const ConnectionProfile&, const CatalogNode&);
QString tablespaceActionName(TablespaceAction);
QStringList tablespacePlannerOptions(DatabaseKind);
QString tablespaceSql(const ConnectionProfile&, const CatalogNode&, const TablespaceRequest&);
CatalogResult loadTablespaces(Database&, const ConnectionProfile&, const Cancellation&);
QString readMariaDbTableTablespace(Database&, const CatalogNode&, const Cancellation&);
QString readMySqlTableTablespace(Database&, const CatalogNode&, const Cancellation&);
CatalogObjectDetails readTablespaceDetails(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
CatalogObjectDetails readIndexTablespaceSettings(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
CatalogObjectChangeResult applyTablespace(const ConnectionProfile&, const CatalogNode&, const TablespaceRequest&,
                                          const Cancellation&);
bool supportsDb2TableMove(DatabaseKind, const CatalogNode&);
Db2TableMoveState readDb2TableMove(const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString db2TableMoveSql(const ConnectionProfile&, const CatalogNode&, const Db2TableMoveRequest&);
Db2TableMoveResult moveDb2Table(const ConnectionProfile&, const CatalogNode&, const Db2TableMoveRequest&, const Cancellation&);
}
Q_DECLARE_METATYPE(navidog::Db2TableMoveState)
Q_DECLARE_METATYPE(navidog::Db2TableMoveResult)
