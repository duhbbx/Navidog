#pragma once
#include <QJsonObject>
#include <QString>

class QWidget;

QWidget *createAgentMcpSettings(const QString &directory, QWidget *parent);
bool editAgentDatabaseScopes(QWidget *parent, const QString &initial, bool readPermission, QJsonObject &scopes);
