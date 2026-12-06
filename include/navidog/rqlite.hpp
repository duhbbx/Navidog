#pragma once

#include "types.hpp"

namespace navidog {
bool isRqliteInfoCommand(const QString&);

struct RqliteRequest {
    QByteArray path, body;
};
RqliteRequest rqliteSqlRequest(const QString&, const QVector<QVariant>&, bool readOnly, int seconds,
                               bool definition = false);
QueryResult decodeRqliteResult(const QByteArray&, QueryLimits, const Cancellation&);
}
