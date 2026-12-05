#pragma once

#include "source_design.hpp"

namespace navidog {
enum class DamengArgumentMode { Value, Null, Default };
struct DamengArgument {
    DamengArgumentMode mode = DamengArgumentMode::Null;
    QString text;
};
struct DamengCall {
    QString sql;
    QVector<JdbcCallParameter> parameters;
};
bool damengRoutineInput(const CatalogNode&);
QString damengDebugCallSql(const SourceDefinition&, const QHash<int,QString>&);
DamengCall damengRoutineCall(const SourceDefinition&, const QHash<int,DamengArgument>&);
QueryResult executeDamengRoutine(const ConnectionProfile&, const SourceDefinition&,
                                 const QHash<int,DamengArgument>&, const Cancellation&);
}
