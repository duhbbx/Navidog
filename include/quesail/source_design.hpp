#pragma once
#include "catalog.hpp"
#include <QHash>
#include <QJsonObject>
namespace quesail {
struct SourceDefinition {
    CatalogNode node;
    QString sql,sqlMode,debugSql;
    QVector<CatalogNode> parameters;
    QJsonObject creationContext;
    bool exists=false;
};
struct SourceDesignResult {
    SourceDefinition definition;
    // Recovery snapshots if replacing another part removes a definition or
    // leaves an uncertain outcome. Keep their source as reviewable drafts.
    QVector<SourceDefinition> dependentDrafts;
    QString error,refreshError,warning;
    bool applied=false,deleted=false,rolledBack=false,restored=false,partial=false,cancelled=false;
};
inline bool isRoutineObject(const QString& kind) {return kind=="function" || kind=="procedure";}
inline bool isPackageMember(const CatalogNode& n) {return isRoutineObject(n.kind) && !n.tableProperties.value("packageName").toString().isEmpty();}
inline bool isSourceRelation(const QString& kind) {return kind=="view" || kind=="materializedView";}
constexpr bool supportsMaterializedViewRevision(DatabaseKind kind) {
    return kind==DatabaseKind::PrestoSql || kind==DatabaseKind::H2 || kind==DatabaseKind::GBase8a || kind==DatabaseKind::Oscar;
}
bool supportsSourceDesign(DatabaseKind,const QString& kind);
bool supportsSourceDesign(DatabaseKind,const CatalogNode&);
DatabaseKind genericJdbcViewDialect(const CatalogNode&);
bool genericJdbcPostgresObject(const CatalogNode&);
QString genericJdbcViewSaveSql(const CatalogNode&,const QString&,bool existing);
SourceDefinition materializedViewRevisionDraft(const ConnectionProfile&, const SourceDefinition&, const QString& newName);
QString sourceTemplate(const ConnectionProfile&,const CatalogNode&);
QString normalizeOceanBaseTriggerDefiner(QString sql);
QString rewriteSourceTarget(const QString&,const ConnectionProfile&,const CatalogNode&);
QString sourceCallSql(const ConnectionProfile&,const SourceDefinition&);
bool oracleRoutineInput(const CatalogNode& parameter);
// Keys are indices in SourceDefinition::parameters. Empty input is SQL NULL.
QString oracleRoutineCallSql(const ConnectionProfile&, const SourceDefinition&, const QHash<int, QString>& inputs);
QString sourceDropSql(const ConnectionProfile&,const CatalogNode&);
SourceDefinition readSourceDefinition(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
SourceDesignResult applySourceChanges(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,const QString&,bool remove,const Cancellation&);
}
Q_DECLARE_METATYPE(quesail::SourceDesignResult)
