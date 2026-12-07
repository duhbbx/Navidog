#pragma once
#include "catalog.hpp"
#include <QJsonObject>
#include <optional>
namespace navidog {
enum class NamespaceKind { Database, Schema };
struct KeyspaceSettings {
    QJsonObject replication;
    bool durableWrites = true;
    bool operator==(const KeyspaceSettings& other) const {
        return replication == other.replication && durableWrites == other.durableWrites;
    }
};
struct NamespaceDraft {
    NamespaceKind kind=NamespaceKind::Database;
    QString name, owner, charset, collation, filePath;
    QString sqlCompatibility;
    // Runtime only. Never serialize this draft or include the password in previews.
    QString password, defaultTablespace, temporaryTablespace;
    int quotaMiB=0;
    bool grantSession=true, accountLocked=false;
    QString keyspaceReplication;
    bool keyspaceDurableWrites = true;
    std::optional<KeyspaceSettings> keyspaceBaseline;
    QString firstCollection;
};
struct NamespaceOptions {
    QStringList owners, charsets, collations;
    QStringList tablespaces, temporaryTablespaces;
    // Parallel list for filtering collations by character set.
    QStringList collationCharsets;
    QString error;
    QString keyspaceDatacenter;
    std::optional<KeyspaceSettings> keyspace;
};
struct NamespaceResult { QString error; bool applied=false, cancelled=false, partial=false; };
bool supportsNamespace(DatabaseKind,NamespaceKind);
bool isSystemKeyspace(const QString& name);
// These engines support explicit schemas within the current connection.
constexpr bool supportsRestrictedSchemaDdl(DatabaseKind kind) {
    return kind == DatabaseKind::Db2 || kind == DatabaseKind::Dameng || kind == DatabaseKind::HsqlDb || kind == DatabaseKind::Derby || isH2Family(kind);
}
bool protectedSchema(DatabaseKind, const QString& name);
bool supportsDb2SchemaCascade(const QString& name);
KeyspaceSettings readKeyspaceSettings(Database&, const QString& name, const Cancellation&);
std::optional<QString> editableKeyspaceReplication(const KeyspaceSettings&);
bool supportsNamespaceDrop(DatabaseKind,NamespaceKind);
// SQL preview only; credentials are always redacted.
QString namespaceSql(const ConnectionProfile&,const NamespaceDraft&);
QString dropNamespaceSql(const ConnectionProfile&,NamespaceKind,const QString& name,bool cascade=false);
NamespaceOptions loadNamespaceOptions(const ConnectionProfile&,NamespaceKind,const Cancellation&,
                                      const QString& keyspace = {});
// Independent connection: never commits a query tab's transaction.
NamespaceResult createNamespace(const ConnectionProfile&,const NamespaceDraft&,const Cancellation&);
NamespaceResult dropNamespace(const ConnectionProfile&,NamespaceKind,const QString& name,const Cancellation&,bool cascade=false,const QString& expectedIdentity={});
}
Q_DECLARE_METATYPE(navidog::NamespaceOptions)
Q_DECLARE_METATYPE(navidog::NamespaceResult)
