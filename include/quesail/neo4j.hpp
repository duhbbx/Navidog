#pragma once

#include "quesail/catalog.hpp"
#include "quesail/background_tasks.hpp"

namespace quesail {

enum class Neo4jSchemaAction { RangeIndex, TextIndex, Unique, Exists, DropIndex, DropConstraint };
QString neo4jIdentifier(const QString&);
QString neo4jDatabaseDdl(const QString&, bool drop, bool cascadeAliases=false);
QString neo4jSchemaDdl(Neo4jSchemaAction, bool relationship, const QString& token,
                      const QString& name, const QStringList& properties);
QString exportNeo4jStructure(const ConnectionProfile&, const CatalogNode&, const QString&, const TaskContext&);

}
