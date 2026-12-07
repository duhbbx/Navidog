#include "quesail/ai_profiles.hpp"
#include "quesail/local_store.hpp"
#include "quesail/secret_store.hpp"
#include <QFileInfo>
#include <QJsonDocument>
#include <QSettings>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
constexpr auto catalogKey = "ai-model-catalog-v2";
constexpr auto appearanceKey = "ai-assistant-preferences-v1";

QString providerKey(AiProviderKind provider) {
    switch (provider) {
    case AiProviderKind::Codex: return "codex";
    case AiProviderKind::ClaudeCode: return "claude";
    default: return "api";
    }
}

AiProviderKind providerFromKey(const QString &key) {
    if (key == "codex") return AiProviderKind::Codex;
    if (key == "claude") return AiProviderKind::ClaudeCode;
    return AiProviderKind::Api;
}

QString secretId(const AiProfile &profile) {
    // A credential is bound to the provider and destination. Editing a profile's
    // address cannot forward its old key or custom headers to the new service.
    return profile.id + ':' + aiApiKey(profile.api) + ':' + profile.endpoint;
}
}

AiAssistantPreferences loadAiAssistantPreferences(const QString &workspace) {
    if (!QFileInfo(workspace).isFile())
        return {};
    const auto saved = LocalStore(workspace).document(appearanceKey);
    const auto data = saved ? QJsonDocument::fromJson(*saved).object() : QJsonObject{};
    const auto size = data.value("fontSize").toInt();
    return {data.value("fontFamily").toString().left(128), size >= 10 && size <= 24 ? size : 0,
            data.value("startInAgent").toBool(), data.value("restoreLastTurn").toBool(true)};
}

void saveAiAssistantPreferences(const QString &workspace, const AiAssistantPreferences &preferences) {
    LocalStore(workspace).putDocument(appearanceKey, QJsonDocument(QJsonObject{
        {"fontFamily", preferences.fontFamily}, {"fontSize", preferences.fontSize},
        {"startInAgent", preferences.startInAgent}, {"restoreLastTurn", preferences.restoreLastTurn}}).toJson(QJsonDocument::Compact));
}

AiProfileCatalog loadAiProfiles(const QString &workspace) {
    AiProfileCatalog catalog;
    std::optional<QByteArray> saved;
    if (QFileInfo(workspace).isFile())
        saved = LocalStore(workspace).document(catalogKey);
    if (!saved) {
        QSettings old;
        if (!old.value("ai/endpoint").toString().isEmpty()) {
            AiProfile profile;
            profile.id = "legacy";
            profile.name = QStringLiteral("原有模型配置");
            profile.endpoint = old.value("ai/endpoint").toString();
            profile.model = old.value("ai/model").toString();
            catalog.entries.append(profile);
            catalog.current = profile.id;
        }
        return catalog;
    }
    const auto document = QJsonDocument::fromJson(*saved);
    if (!document.isObject())
        throw std::runtime_error("AI 模型配置无法读取");
    catalog.current = document.object().value("current").toString();
    for (const auto &item : document.object().value("profiles").toArray()) {
        const auto row = item.toObject();
        AiProfile profile;
        profile.id = row.value("id").toString();
        profile.name = row.value("name").toString();
        profile.endpoint = row.value("endpoint").toString();
        profile.model = row.value("model").toString();
        profile.executable = row.value("executable").toString();
        profile.reasoning = row.value("reasoning").toString();
        profile.proxy = row.value("proxy").toString();
        profile.api = aiApiFromKey(row.value("api").toString());
        profile.provider = providerFromKey(row.value("provider").toString());
        profile.rounds = std::clamp(row.value("rounds").toInt(8), 1, 16);
        profile.maxRetries = std::clamp(row.value("maxRetries").toInt(2), 0, 3);
        profile.contextTokens = std::clamp(row.value("contextTokens").toInt(), 0, 1000000);
        profile.outputTokens = std::clamp(row.value("outputTokens").toInt(), 0, 100000);
        profile.sendApiKey = row.value("sendApiKey").toBool(true);
        if (!profile.id.isEmpty() && !profile.name.isEmpty())
            catalog.entries.append(std::move(profile));
        if (catalog.entries.size() == 40)
            break;
    }
    return catalog;
}

void saveAiProfiles(const QString &workspace, const AiProfileCatalog &catalog) {
    QJsonArray entries;
    for (const auto &profile : catalog.entries)
        entries.append(QJsonObject{{"id", profile.id}, {"name", profile.name}, {"endpoint", profile.endpoint},
            {"model", profile.model}, {"executable", profile.executable}, {"api", aiApiKey(profile.api)},
            {"provider", providerKey(profile.provider)}, {"rounds", profile.rounds}, {"maxRetries", profile.maxRetries},
            {"reasoning", profile.reasoning}, {"proxy", profile.proxy}, {"contextTokens", profile.contextTokens},
            {"outputTokens", profile.outputTokens}, {"sendApiKey", profile.sendApiKey}});
    LocalStore(workspace).putDocument(catalogKey, QJsonDocument(
        QJsonObject{{"current", catalog.current}, {"profiles", entries}}).toJson(QJsonDocument::Compact));
}

const AiProfile *activeAiProfile(const AiProfileCatalog &catalog) {
    const auto selected = std::find_if(catalog.entries.cbegin(), catalog.entries.cend(),
        [&catalog](const auto &profile) { return profile.id == catalog.current; });
    return selected == catalog.entries.cend() ?
        (catalog.entries.isEmpty() ? nullptr : &catalog.entries.front()) : &*selected;
}

AiProfileSecrets loadAiProfileSecrets(const QString &workspace, const AiProfile &profile) {
    AiProfileSecrets secrets;
    if (!QFileInfo(workspace).isFile())
        return secrets;
    const auto doc = QJsonDocument::fromJson(readWorkspaceSecret(workspace, secretId(profile))).object();
    secrets.key = doc.value("key").toString().toUtf8();
    const auto headers = doc.value("headers").toObject();
    for (auto it = headers.begin(); it != headers.end(); ++it)
        secrets.headers.insert(it.key().toLatin1(), it.value().toString().toUtf8());
    return secrets;
}

void saveAiProfileSecrets(const QString &workspace, const AiProfile &profile, const AiProfileSecrets &secrets) {
    QJsonObject headers;
    for (auto it = secrets.headers.cbegin(); it != secrets.headers.cend(); ++it)
        headers.insert(QString::fromLatin1(it.key()), QString::fromUtf8(it.value()));
    const auto content = secrets.key.isEmpty() && headers.isEmpty() ? QByteArray{} :
        QJsonDocument(QJsonObject{{"key", QString::fromUtf8(secrets.key)}, {"headers", headers}}).toJson(QJsonDocument::Compact);
    writeWorkspaceSecret(workspace, secretId(profile), content);
}

AiModelRequest aiModelRequest(const AiProfile &profile, const AiProfileSecrets &secrets) {
    return {profile.api, aiCompletionEndpoint(profile.endpoint, profile.api), profile.model,
            profile.sendApiKey ? secrets.key : QByteArray{}, secrets.headers, profile.reasoning, profile.proxy,
            profile.maxRetries, profile.contextTokens, profile.outputTokens};
}

AiCliKind aiCliKind(AiProviderKind provider) {
    return provider == AiProviderKind::ClaudeCode ? AiCliKind::ClaudeCode : AiCliKind::Codex;
}
}
