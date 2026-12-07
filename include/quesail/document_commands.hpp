#pragma once
#include <QJsonObject>
#include <QStringList>
namespace quesail {
struct CatalogNode;
struct DocumentCommand {
    QString name, error;
    QJsonObject options;
    int position = 0;
};
DocumentCommand parseDocumentCommand(const QString&);
bool isSystemMongoDatabase(const QString& name);
bool isMongoAccountCommand(const QString& command);
bool supportsDocumentDbCommand(const QString& command);
QString mongoDatabaseLookupCommand(const QString& name);
QStringList mongoCommandNames();
QStringList mongoCommandOptions(const QString& command);
CatalogNode mongoIndexNode(const CatalogNode& collection, const QJsonObject& definition);
QString mongoCatalogCommand(const QString& command, const QString& collection = {});
QString mongoCommandDraft(const QString& command, const QString& collection,
                          const QString& index = {}, const QJsonObject& indexOptions = {});
}
