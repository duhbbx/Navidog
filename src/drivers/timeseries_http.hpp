#pragma once
#include "quesail/types.hpp"

namespace quesail::native {
struct TimeSeriesHttpQuery {
    QByteArray target;
    QByteArray body;
    QByteArray contentType;
    QByteArray accept;
    QByteArray method = "POST";
};

TimeSeriesHttpQuery influxFluxQuery(const QString& script, const QString& organization);
TimeSeriesHttpQuery influxQlV1Query(const QString& script, const QString& database);
QueryResult decodeInfluxQlV1(const QByteArray& body, QueryLimits limits, const Cancellation& cancel);
TimeSeriesHttpQuery influxV3Query(const QString& script, const QString& database, bool readOnly);
QueryResult decodeInfluxV3(const QByteArray& body, QueryLimits limits, const Cancellation& cancel);
TimeSeriesHttpQuery victoriaMetricsQuery(const QString& script, const QString& defaultTenant);
QueryResult decodeVictoriaMetrics(const QByteArray& body, QueryLimits limits, const Cancellation& cancel);
QueryResult decodeInfluxFlux(const QByteArray& body, QueryLimits limits, const Cancellation& cancel);
}
