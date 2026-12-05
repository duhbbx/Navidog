#pragma once
#include "source_design.hpp"
#include "table_design.hpp"

namespace navidog {
struct TimescaleDimension {
    QString column, interval;
    bool numeric = false;
    int partitions = 0;
    QString customFunctionSchema, customFunction, nowSchema, nowFunction;
};
struct TimescaleHypertable {
    bool exists = false, compressed = false;
    qint64 chunks = 0;
    QString extensionSchema;
    QStringList tablespaces;
    QVector<TimescaleDimension> dimensions;
};

QString timescaleExtensionSchema(Database&, const Cancellation&, bool required = true);
TimescaleHypertable readTimescaleHypertable(Database&, const CatalogNode&, const Cancellation&);
QStringList timescalePartitionSql(const CatalogNode&, const QVector<TimescaleDimension>&, const QString& extensionSchema);
QString timescaleNewHypertableSql(const TableDefinition&, const QString& extensionSchema = {});
std::optional<SourceDefinition> readTimescaleContinuousAggregate(Database&, const CatalogNode&, const Cancellation&);
QString timescaleContinuousTemplate(const CatalogNode&);
}
