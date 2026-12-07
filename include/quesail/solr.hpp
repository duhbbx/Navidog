#pragma once

#include <QJsonObject>

namespace quesail {
enum class SolrMode { Unknown, Standalone, Cloud };

struct SolrIndexChange {
    QString name, identity, vacantCore;
    QByteArray path;
};

SolrMode solrMode(const QJsonObject& systemInfo);
QByteArray solrIndexCatalogPath(SolrMode, const QString& name = {});
QJsonObject solrIndexCatalog(SolrMode, const QJsonObject& response);
QString solrIndexIdentity(SolrMode, const QString& name, const QJsonObject& entry);
SolrIndexChange solrIndexChange(SolrMode, bool readOnly, const QJsonObject& command);
QByteArray solrResourcePath(const QString& index);
QJsonObject solrSearchBody(const QJsonObject& command, int maximumRows, int& visibleRows);
void verifySolrResponse(const QJsonObject& response);
}
