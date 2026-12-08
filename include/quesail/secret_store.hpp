#pragma once
#include "types.hpp"
#include <functional>
namespace quesail {
class LocalStore;
bool systemSecretStoreAvailable();
bool localSecretStoreAvailable();
bool hasRememberedSecrets(const ConnectionProfile&);
void saveConnectionSecrets(const ConnectionProfile&, LocalStore* transaction=nullptr);
void loadConnectionSecrets(ConnectionProfile&);
QByteArray readWorkspaceSecret(const QString &workspace, const QString &name);
void mutateWorkspaceSecret(const QString &workspace, const QString &name,
                           const std::function<QByteArray (const QByteArray &)> &update,
                           int maxBytes = 60000);
void writeWorkspaceSecret(const QString &workspace, const QString &name, const QByteArray &value);
void removeConnectionSecrets(const QString& profileId);
}
