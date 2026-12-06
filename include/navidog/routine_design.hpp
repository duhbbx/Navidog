#pragma once
#include "source_design.hpp"
namespace navidog {
// SQL compatibility is separate from the connection's actual driver/transport.
DatabaseKind routineSqlKind(DatabaseKind);
bool usesGaussRoutines(DatabaseKind);
bool supportsRoutineDesign(DatabaseKind, const QString& kind);
bool hasSpecializedRoutineDesign(DatabaseKind);
QString routineDesignHint(DatabaseKind);
QString routineInputTypeSignature(const QVector<CatalogNode>&);
QString preserveDb2SpecificName(const QString&,const CatalogNode&);
QVector<CatalogNode> readDb2RoutineParameters(Database&, const CatalogNode&, const Cancellation&);
CatalogResult loadRoutineCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
SourceDefinition readRoutineDefinition(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString routineTemplate(const ConnectionProfile&, const CatalogNode&);
QString routineDropSql(const ConnectionProfile&, const CatalogNode&);
QString rewriteRoutineTarget(const QString&, const ConnectionProfile&, const CatalogNode&);
SourceDesignResult applyRoutineChanges(const ConnectionProfile&, const SourceDefinition&, const CatalogNode&,
                                     const QString&, bool, const Cancellation&);
}
