#pragma once
#include "quesail/database.hpp"

namespace quesail {
enum class HttpServiceAuth { Basic, BasicOrApiKey, ApiKey, Bearer, ChromaToken, ConsulToken, Influx, Nacos, Dynamo };
struct HttpServiceInfo {
    DatabaseKind kind;
    const char *key;
    const char *name;
    int port;
    HttpServiceAuth auth;
    const char *documentation;
    const char *resourceLabel = nullptr;
};
const HttpServiceInfo *httpServiceInfo(DatabaseKind kind);
const QVector<HttpServiceInfo> &httpServiceInfos();
bool usesTimeSeriesHttpQuery(DatabaseKind kind);
void validateHttpService(const ConnectionProfile &profile);
std::unique_ptr<Database> connectHttpService(const ConnectionProfile &profile);
std::unique_ptr<Database> connectMqtt(const ConnectionProfile &profile);
}
