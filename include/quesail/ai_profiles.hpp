#pragma once
#include "ai_completion.hpp"
#include "ai_local_cli.hpp"

namespace quesail {

enum class AiProviderKind { Api, Codex, ClaudeCode };

struct AiProfile {
    QString id, name, endpoint, model, executable, reasoning, proxy;
    AiProviderKind provider = AiProviderKind::Api;
    AiApi api = AiApi::ChatCompletions;
    int rounds = 8;
    int maxRetries = 2;
    int contextTokens = 0;
    int outputTokens = 0;
    bool sendApiKey = true;
    int discoveredContextTokens = 0;
    QString providerPreset;
};

enum class AiDraftTarget { NewQuery, MatchingEditor };
enum class AiChatDensity { Dense, Compact, Medium, Relaxed };

inline constexpr int defaultAiSqlStatements = 12;
inline constexpr int maxAiSqlStatements = 128;
inline constexpr int defaultAiSqlBytes = 12000;
inline constexpr int maxAiSqlBytes = 128 * 1024;

struct AiAssistantPreferences {
    QString fontFamily;
    int fontSize = 0;
    AiChatDensity density = AiChatDensity::Compact;
    bool startInAgent = false;
    bool restoreLastTurn = true;
    bool sendResultPreview = false;
    bool sendCurrentSql = false;
    AiDraftTarget draftTarget = AiDraftTarget::NewQuery;
    bool useCustomSkillDirectory = false;
    QString skillDirectory;
    bool autoSkills = false;
    std::optional<int> maxRetries;
    QString globalPrompt;
    QJsonObject templates;
    int sqlStatementLimit = defaultAiSqlStatements;
    int sqlByteLimit = defaultAiSqlBytes;

    bool operator==(const AiAssistantPreferences &other) const;

};

AiAssistantPreferences loadAiAssistantPreferences(const QString &workspace);
void saveAiAssistantPreferences(const QString &workspace, const AiAssistantPreferences &preferences);

struct AiProfileCatalog {
    QVector<AiProfile> entries;
    QString current;
};

struct AiProfileSecrets {
    QByteArray key;
    QMap<QByteArray, QByteArray> headers;
};

AiProfileCatalog loadAiProfiles(const QString &workspace);
void saveAiProfiles(const QString &workspace, const AiProfileCatalog &catalog);
const AiProfile *activeAiProfile(const AiProfileCatalog &catalog);
AiProfileSecrets loadAiProfileSecrets(const QString &workspace, const AiProfile &profile);
void saveAiProfileSecrets(const QString &workspace, const AiProfile &profile, const AiProfileSecrets &secrets);
int aiContextBudget(const AiProfile &profile);
AiModelRequest aiModelRequest(const AiProfile &profile, const AiProfileSecrets &secrets);
AiCliKind aiCliKind(AiProviderKind provider);

}
