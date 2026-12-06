#pragma once

#include "types.hpp"

namespace navidog {
struct SqliteHttpRequest {
    QByteArray path, body;
};

bool isSqliteHttpInfoCommand(const QString&);
bool validateSqliteHttpStatement(const QString&, qsizetype parameterCount, bool readOnly, bool definition);

SqliteHttpRequest rqliteSqlRequest(const QString&, const QVector<QVariant>&, bool readOnly, int seconds,
                                   bool definition = false);
QueryResult decodeRqliteResult(const QByteArray&, QueryLimits, const Cancellation&);

SqliteHttpRequest tursoSqlRequest(const QString&, const QVector<QVariant>&, bool readOnly, bool definition = false);
QueryResult decodeTursoResult(const QByteArray&, QueryLimits, const Cancellation&);
}
