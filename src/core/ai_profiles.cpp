#include "quesail/ai_profiles.hpp"
#include "quesail/local_store.hpp"
#include "quesail/secret_store.hpp"
#include <QFileInfo>
#include <QJsonDocument>
#include <QSettings>
#include <algorithm>
#include <stdexcept>
#include <tuple>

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

QString densityKey(AiChatDensity density) {
    switch (density) {
    case AiChatDensity::Dense: return "dense";
    case AiChatDensity::Medium: return "medium";
    case AiChatDensity::Relaxed: return "relaxed";
    default: return "compact";
    }
}

QString secretId(const AiProfile &profile) {
    // A credential is bound to the provider and destination. Editing a profile's
    // address cannot forward its old key or custom headers to the new service.
    return profile.id + ':' + aiApiKey(profile.api) + ':' + profile.endpoint;
}
}

bool AiAssistantPreferences::operator==(const AiAssistantPreferences &other) const {
    return std::tie(fontFamily, fontSize, density, startInAgent, restoreLastTurn, sendResultPreview, sendCurrentSql, draftTarget,
                    useCustomSkillDirectory, skillDirectory, autoSkills, maxRetries, globalPrompt, templates,
                    sqlStatementLimit, sqlByteLimit) ==
           std::tie(other.fontFamily, other.fontSize, other.density, other.startInAgent, other.restoreLastTurn, other.sendResultPreview, other.sendCurrentSql,
                    other.draftTarget, other.useCustomSkillDirectory, other.skillDirectory, other.autoSkills,
                    other.maxRetries, other.globalPrompt, other.templates, other.sqlStatementLimit, other.sqlByteLimit);
}

AiAssistantPreferences loadAiAssistantPreferences(const QString &workspace) {
    AiAssistantPreferences result;
    if (!QFileInfo(workspace).isFile())
        return result;
    const LocalStore store(workspace);
    const auto data = QJsonDocument::fromJson(store.document(appearanceKey).value_or(QByteArray{})).object();
    result.sqlStatementLimit = std::clamp(data.value("sqlStatementLimit").toInt(defaultAiSqlStatements),
                                           1, maxAiSqlStatements);
    result.sqlByteLimit = std::clamp(data.value("sqlByteLimit").toInt(defaultAiSqlBytes), 1, maxAiSqlBytes);
    const auto size = data.value("fontSize").toInt();
    result.fontFamily = data.value("fontFamily").toString().left(128);
    result.fontSize = size >= 10 && size <= 24 ? size : 0;
    const auto density = data.value("density").toString();
    for (const auto mode : {AiChatDensity::Dense, AiChatDensity::Medium, AiChatDensity::Relaxed})
        if (density == densityKey(mode))
            result.density = mode;
    result.startInAgent = data.value("startInAgent").toBool();
    result.restoreLastTurn = data.value("restoreLastTurn").toBool(true);
    result.sendResultPreview = data.value("sendResultPreview").toBool();
    result.sendCurrentSql = data.value("sendCurrentSql").toBool();
    result.draftTarget = data.value("draftTarget").toString() == "matching-editor" ?
        AiDraftTarget::MatchingEditor : AiDraftTarget::NewQuery;
    result.skillDirectory = data.contains("skillDirectory") ? data.value("skillDirectory").toString() :
        QString::fromUtf8(store.document("ai-skill-directory").value_or(QByteArray{}));
    result.useCustomSkillDirectory = data.value("useCustomSkillDirectory").toBool(!result.skillDirectory.isEmpty());
    if (data.value("maxRetries").isDouble())
        result.maxRetries = std::clamp(data.value("maxRetries").toInt(), 0, aiMaxRequestRetries);

    const auto prompts = data.contains("globalPrompt") ? data :
        QJsonDocument::fromJson(store.document("ai-prompts-v2").value_or(QByteArray{})).object();
    result.globalPrompt = prompts.value("globalPrompt").toString(prompts.value("global").toString()).left(8000);
    result.autoSkills = prompts.value("autoSkills").toBool();
    const auto templates = prompts.value("templates").toObject();
    for (auto it = templates.begin(); it != templates.end() && result.templates.size() < 30; ++it) {
        if (!it.key().trimmed().isEmpty() && it.key().size() <= 80 && it.value().isString())
            result.templates.insert(it.key(), it.value().toString().left(5000));
    }
    return result;
}

void saveAiAssistantPreferences(const QString &workspace, const AiAssistantPreferences &preferences) {
    LocalStore(workspace).putDocument(appearanceKey, QJsonDocument(QJsonObject{
        {"fontFamily", preferences.fontFamily}, {"fontSize", preferences.fontSize},
        {"density", densityKey(preferences.density)},
        {"startInAgent", preferences.startInAgent}, {"restoreLastTurn", preferences.restoreLastTurn},
        {"sendResultPreview", preferences.sendResultPreview},
        {"sendCurrentSql", preferences.sendCurrentSql},
        {"draftTarget", preferences.draftTarget == AiDraftTarget::MatchingEditor ? "matching-editor" : "new-query"},
        {"useCustomSkillDirectory", preferences.useCustomSkillDirectory}, {"skillDirectory", preferences.skillDirectory},
        {"autoSkills", preferences.autoSkills},
        {"maxRetries", preferences.maxRetries ? QJsonValue(*preferences.maxRetries) : QJsonValue(QJsonValue::Null)},
        {"sqlStatementLimit", std::clamp(preferences.sqlStatementLimit, 1, maxAiSqlStatements)},
        {"sqlByteLimit", std::clamp(preferences.sqlByteLimit, 1, maxAiSqlBytes)},
        {"globalPrompt", preferences.globalPrompt}, {"templates", preferences.templates}}).toJson(QJsonDocument::Compact));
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
        profile.providerPreset = row.value("providerPreset").toString();
        profile.rounds = std::clamp(row.value("rounds").toInt(8), 1, aiMaxToolRounds);
        profile.maxRetries = std::clamp(row.value("maxRetries").toInt(2), 0, aiMaxRequestRetries);
        profile.contextTokens = std::clamp(row.value("contextTokens").toInt(), 0, aiMaxContextTokens);
        const auto savedOutput = row.value("outputTokens").toInt();
        profile.outputTokens = savedOutput <= 0 ? 0 : std::clamp(savedOutput, aiMinOutputTokens, aiMaxOutputTokens);
        profile.discoveredContextTokens = std::clamp(row.value("discoveredContextTokens").toInt(), 0, aiMaxContextTokens);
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
            {"provider", providerKey(profile.provider)}, {"providerPreset", profile.providerPreset},
            {"rounds", profile.rounds}, {"maxRetries", profile.maxRetries},
            {"reasoning", profile.reasoning}, {"proxy", profile.proxy}, {"contextTokens", profile.contextTokens},
            {"outputTokens", profile.outputTokens}, {"sendApiKey", profile.sendApiKey},
            {"discoveredContextTokens", profile.discoveredContextTokens}});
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

int aiContextBudget(const AiProfile &profile) {
    return profile.contextTokens > 0 ? profile.contextTokens : profile.discoveredContextTokens;
}

AiModelRequest aiModelRequest(const AiProfile &profile, const AiProfileSecrets &secrets) {
    return {profile.api, aiCompletionEndpoint(profile.endpoint, profile.api), profile.model,
            profile.sendApiKey ? secrets.key : QByteArray{}, secrets.headers, profile.reasoning, profile.proxy,
            profile.maxRetries, aiContextBudget(profile), profile.outputTokens};
}

AiCliKind aiCliKind(AiProviderKind provider) {
    return provider == AiProviderKind::ClaudeCode ? AiCliKind::ClaudeCode : AiCliKind::Codex;
}
}
