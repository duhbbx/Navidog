#pragma once

#include "quesail/metadata_cache.hpp"
#include "quesail/ai_profiles.hpp"
#include <QDockWidget>
#include <functional>

class QLabel;
class QPlainTextEdit;
class QPushButton;
class QCheckBox;
class QComboBox;
namespace quesail { class AiAgent; class AiLocalCli; }

struct AiQueryContext {
    QString profileId, profileName, identity, database, schema, selection;
    quesail::DatabaseKind driver = quesail::DatabaseKind::Unknown;
    quesail::MetadataSnapshotPtr metadata;
    QString error;
    QJsonObject result;
};

class AiAssistant final : public QDockWidget {
public:
    using Context = std::function<AiQueryContext()>;
    using Profiles = std::function<QVector<quesail::ConnectionProfile>()>;
    using OpenDraft = std::function<bool(const AiQueryContext &, const QString &)>;
    using Credentials = std::function<std::optional<quesail::ConnectionProfile>(const QString &)>;
    using ExecuteReview = std::function<bool(const QJsonObject &)>;

    AiAssistant(const QString &directory, Context context, Profiles profiles, OpenDraft openDraft,
                ExecuteReview executeReview, Credentials credentials, QWidget *parent);
    void refreshContext();
    void includeEditorSelection();

private:
    QWidget *createQuestionPage();
    QWidget *createToolsPage();
    void showModelSettings();
    void showPermissions();
    void showReviews();
    void showRequestPreview();
    void send();
    void setBusy(bool);
    void displayTurn(int index);
    bool isBusy() const;
    void complete(const QString &answer);
    void fail(const QString &error);
    void refreshModelPicker();
    void loadHistory();
    void saveHistory();
    void attachFile();
    void chooseSkill();
    void showPrompts();
    void exportTurn();
    bool canAttachHistory(const AiQueryContext &context) const;
    QJsonArray messages(const AiQueryContext &context) const;

    QString directory_, draft_, visibleContext_, sessionId_, fileName_, fileBody_;
    QString skillName_, skillBody_, globalPrompt_;
    QCheckBox *allowSkills_;
    QJsonObject templates_;
    quesail::AiProfileCatalog models_;
    QHash<QString, quesail::AiProfileSecrets> sessionSecrets_;
    Context context_;
    Profiles profiles_;
    OpenDraft openDraft_;
    ExecuteReview executeReview_;
    Credentials credentials_;
    struct Turn {
        AiQueryContext context;
        QString modelId, session, question, answer, timestamp;
    };
    QVector<Turn> turns_;
    std::optional<Turn> pending_;
    AiQueryContext draftContext_;
    quesail::AiCompletion *client_;
    quesail::AiAgent *agent_;
    quesail::AiLocalCli *local_;
    QLabel *contextLabel_, *status_, *toolsStatus_;
    QPlainTextEdit *question_, *answer_, *trace_;
    QCheckBox *includeSelection_, *includeSchema_, *includeHistory_, *includeError_, *includeResult_, *keepHistory_;
    QComboBox *mode_, *modelPicker_;
    QLabel *attachmentsLabel_;
    QComboBox *history_;
    QPushButton *preview_, *send_, *stop_, *openSql_;
    QAction *sendShortcut_ = nullptr;
};
