#pragma once

#include "quesail/metadata_cache.hpp"
#include "quesail/ai_profiles.hpp"
#include <QDockWidget>
#include <QSet>
#include <functional>

class QLabel;
class QPlainTextEdit;
class QTextBrowser;
class QStackedWidget;
class QPushButton;
class QCheckBox;
class QComboBox;
namespace quesail { class AiAgent; class AiLocalCli; }

struct AiQueryContext {
    QString profileId, profileName, identity, database, schema, selection;
    quesail::DatabaseKind driver = quesail::DatabaseKind::Unknown;
    quesail::MetadataSnapshotPtr metadata;
    QString error, failedSql;
    QJsonObject result;
};

class AiAssistant final : public QDockWidget {
public:
    using Context = std::function<AiQueryContext()>;
    using Profiles = std::function<QVector<quesail::ConnectionProfile>()>;
    using OpenDraft = std::function<bool(const AiQueryContext &, const QString &, quesail::AiDraftTarget)>;
    using Credentials = std::function<std::optional<quesail::ConnectionProfile>(const QString &)>;
    using ExecuteReview = std::function<bool(const QJsonObject &)>;

    AiAssistant(const QString &directory, Context context, Profiles profiles, OpenDraft openDraft,
                ExecuteReview executeReview, Credentials credentials,
                QHash<QString, quesail::AiProfileSecrets> &sessionSecrets,
                std::function<void()> modelPreferences, std::function<void()> mcpPreferences, QWidget *parent);
    void refreshContext();
    void reloadModelSettings();
    void includeEditorSelection(bool fixError = false);

private:
    QWidget *createQuestionPage();
    QWidget *createToolsPage();
    void showReviews();
    void showRequestPreview();
    void send();
    void setBusy(bool);
    void showQuestion(const QString &question);
    void updateAttachmentSummary();
    void refreshSendButton();
    void setStatus(const QString &message);
    void displayTurn(int index);
    bool isBusy() const;
    void complete(const QString &answer);
    void fail(const QString &error);
    void finishTurn(const QString &answer, const QString &error = {});
    void removeEditorAttachment();
    void removeFileAndSkill();
    void refreshModelPicker();
    void applyChatFont();
    void loadHistory();
    void saveHistory();
    void attachFile();
    void chooseSkill();
    void exportTurn();
    bool canAttachHistory(const AiQueryContext &context) const;
    AiQueryContext requestContext() const;
    bool hasEditorAttachment() const;
    QJsonArray messages(const AiQueryContext &context) const;

    QString directory_, draft_, visibleContext_, sessionId_, fileName_, fileBody_;
    QString skillName_, skillBody_;
    QSet<QString> activeTemplates_;
    std::optional<bool> includeResultOverride_;
    quesail::AiProfileCatalog models_;
    quesail::AiAssistantPreferences chatPreferences_;
    QHash<QString, quesail::AiProfileSecrets> &sessionSecrets_;
    std::function<void()> modelPreferences_, mcpPreferences_;
    Context context_;
    Profiles profiles_;
    OpenDraft openDraft_;
    ExecuteReview executeReview_;
    Credentials credentials_;
    struct Turn {
        AiQueryContext context;
        QString modelId, session, question, answer, timestamp, error, trace;
    };
    QVector<Turn> turns_;
    std::optional<Turn> pending_;
    std::optional<AiQueryContext> editorAttachment_;
    bool fixingError_ = false;
    AiQueryContext draftContext_;
    quesail::AiCompletion *client_;
    quesail::AiAgent *agent_;
    quesail::AiLocalCli *local_;
    QLabel *contextIcon_, *contextLabel_, *status_, *toolsStatus_, *asked_;
    QPlainTextEdit *question_, *trace_;
    QTextBrowser *answer_;
    QStackedWidget *results_;
    QWidget *empty_, *replyPage_;
    QCheckBox *includeSelection_, *includeSchema_, *includeHistory_, *includeError_, *includeResult_, *keepHistory_;
    QComboBox *mode_, *modelPicker_, *task_;
    QLabel *attachmentsLabel_;
    QWidget *editorAttachmentRow_;
    QLabel *editorAttachmentLabel_;
    QComboBox *history_;
    QPushButton *preview_, *send_, *stop_, *openSql_, *clear_, *newChat_, *attach_, *copy_, *export_;
    QAction *sendShortcut_ = nullptr;
};
