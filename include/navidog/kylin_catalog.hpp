#pragma once

#include "catalog.hpp"
#include "metadata_cache.hpp"
#include "table_design.hpp"
#include <QJsonValue>

namespace navidog {

struct KylinEndpoint {
    QString host, project;
    int port=0;
    bool tls=false;
};

struct KylinApiRequest {
    QByteArray method, target;
    QJsonValue body;
};

enum class KylinAction {
    CreateProject, DeleteProject, LoadSource, ReloadSource, UnloadSource, SampleSource,
    CreateView, ReplaceView, DropView, CreateInternal, EditInternal, LoadInternal, TruncateInternal, DropInternal,
    AddProjectAccess, EditProjectAccess, RevokeProjectAccess, CreateUser, UpdateUser, DeleteUser,
    CreateGroup, DeleteGroup, InspectTableAccess, SetTableAccess, InspectInternalPartitions
};

struct KylinTask {
    KylinAction action;
    CatalogNode node;
    QString name, value, sql, password;
    QStringList members, partitionColumns;
    QString dateFormat;
    int rows=10000;
    bool enabled=true, group=false, cascade=false;
};

QString kylinActionName(KylinAction);
KylinApiRequest kylinActionRequest(const ConnectionProfile&, const KylinTask&);
QJsonArray kylinApiList(const ConnectionProfile&, const QStringList&, QList<QPair<QString,QString>>,
                        const Cancellation&, int limit=5000);
KylinEndpoint kylinEndpoint(const ConnectionProfile&);
ConnectionProfile scopeKylinProject(ConnectionProfile, const QString&);
QString kylinQualifiedName(const CatalogNode&);
KylinApiRequest kylinApiRequest(const QByteArray& method, const QStringList& endpoint,
                               const QList<QPair<QString,QString>>& query={}, const QJsonObject& body={});
QJsonValue parseKylinEnvelope(int status, const QByteArray& response);
QJsonValue callKylinApi(const ConnectionProfile&, const KylinApiRequest&, const Cancellation&);
CatalogResult loadKylinCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
MetadataSnapshot collectKylinMetadata(Database&, const ConnectionProfile&, const QString&, const Cancellation&);
TableDefinition readKylinTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString kylinTableDescription(const TableDefinition&);

}
