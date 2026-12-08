#pragma once

#include "quesail/metadata_cache.hpp"
#include "quesail/ai_profiles.hpp"
#include "quesail/catalog.hpp"
#include <QWidget>
#include <QSet>
#include <functional>

class QLabel;
class QPlainTextEdit;
class QScrollArea;
class QTextBrowser;
class QVBoxLayout;
class QStackedWidget;
class QPushButton;
class QCheckBox;
class QFrame;
class QLineEdit;
class QListWidget;
class QTimer;
namespace quesail { class AiAgent; class AiLocalCli; namespace ui { class ContextSelect; } }

struct AiQueryContext {
    QString profileId, profileName, identity, database, schema, selection;
    QString tabKind, objectName, objectKind, currentSql, executionIdentity;
    bool hasCurrentSql = false;
    quesail::DatabaseKind driver = quesail::DatabaseKind::Unknown;
    quesail::MetadataSnapshotPtr metadata;
    QString error, failedSql;
    QJsonObject result;
};

class AiAssistant final : public QWidget {
    Q_OBJECT
public:
    using Context = std::function<AiQueryContext(bool includeCurrentSql)>;
    using TargetContext = std::function<AiQueryContext(const QString &profile, const QString &database, const QString &schema)>;
    using Namespaces = std::function<QVector<quesail::CatalogNode>(const QString &profile)>;
    using RequestObjects = std::function<bool(const AiQueryContext &)>;
    using Profiles = std::function<QVector<quesail::ConnectionProfile>()>;
    using OpenDraft = std::function<bool(const AiQueryContext &, const QString &, quesail::AiDraftTarget)>;
    using Credentials = std::function<std::optional<quesail::ConnectionProfile>(const QString &)>;
    using ExecuteReview = std::function<bool(const QJsonObject &)>;
    using ExecuteDirect = std::function<QString(const AiQueryContext &, const QString &,
                                             std::function<void(const QString &)>)>;

    AiAssistant(const QString &directory, Context context, Profiles profiles, OpenDraft openDraft,
                ExecuteReview executeReview, Credentials credentials,
                QHash<QString, quesail::AiProfileSecrets> &sessionSecrets,
                std::function<void()> modelPreferences, std::function<void()> mcpPreferences, QWidget *parent);
    void refreshContext();
    void setContextSources(TargetContext target, Namespaces namespaces, RequestObjects requestObjects = {});
    void reloadModelSettings();
    void setDirectExecutor(ExecuteDirect);
    void includeEditorSelection(bool fixError = false);
    void setExpanded(bool expanded);

signals:
    void expansionChanged(bool expanded);

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    QWidget *createQuestionPage();
    void beginConversation();
    void openHistory();
    void updateHistoryItems();
    void selectConversation(const QString &session);
    void renameConversation(const QString &session);
    void pinConversation(const QString &session);
    void deleteConversation(const QString &session);
    void reopenQuestion(const QString &session);
    QString conversationTitle(const QString &session) const;
    void updateConversationHeader();
    void editModelId();
    void editReasoning();
    QString activeModelName(const quesail::AiProfile &profile) const;
    bool agentMode() const;
    void setDefaultMode();
    void showReviews();
    void attachReview(const QString &id);
    void refreshReviewCards();
    void setDirectState(const QString &id, const QString &state, const QString &detail = {});
    QFrame *createReviewCard(const QJsonObject &record);
    QFrame *createSqlCard(const QString &title, const QString &target, const QString &sql,
                          quesail::DatabaseKind driver, const QString &id, bool direct, const QString &reason = {});
    void showRequestPreview();
    void chooseContext();
    void send();
    void setBusy(bool);
    void updateAttachmentSummary();
    void refreshSendButton();
    void setStatus(const QString &message);
    void displayConversation(int index);
    void rebuildTranscript();
    void scrollTranscriptToEnd();
    void appendAnswerDelta(const QString &text);
    void resetPartialAnswer();
    void renderPartialAnswer();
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
    QJsonArray conversationHistory(const AiQueryContext &context, const quesail::AiProfile &profile,
                                   int byteBudget) const;
    AiQueryContext requestContext(bool includeCurrentSql = false) const;
    bool hasEditorAttachment() const;
    QJsonArray messages(const AiQueryContext &context) const;

    QString directory_, visibleContext_, sessionId_, fileName_, fileBody_;
    QString skillName_, skillBody_;
    QSet<QString> activeTemplates_;
    std::optional<bool> includeResultOverride_;
    std::optional<bool> includeCurrentSqlOverride_;
    quesail::AiProfileCatalog models_;
    quesail::AiAssistantPreferences chatPreferences_;
    QHash<QString, quesail::AiProfileSecrets> &sessionSecrets_;
    std::function<void()> modelPreferences_, mcpPreferences_;
    Context context_;
    TargetContext targetContext_;
    Namespaces namespaces_;
    RequestObjects requestObjects_;
    QHash<QString, AiQueryContext> manualContexts_;
    Profiles profiles_;
    OpenDraft openDraft_;
    ExecuteReview executeReview_;
    ExecuteDirect executeDirect_;
    QHash<QString, QStringList> displayedReviews_;
    Credentials credentials_;
    struct Turn {
        AiQueryContext context;
        QString modelId, modelName, modelTarget, session, title, question, answer, timestamp, error, trace;
        QStringList reviews;
        QString directId, directState, directDetail;
        bool requestReview = false;
        bool pinned = false;
    };
    QWidget *appendTranscriptTurn(const Turn &turn, bool waiting = false);
    QVector<Turn> turns_;
    std::optional<Turn> pending_;
    std::optional<AiQueryContext> editorAttachment_;
    bool fixingError_ = false;
    quesail::AiCompletion *client_;
    quesail::AiAgent *agent_;
    quesail::AiLocalCli *local_;
    QLabel *contextLabel_, *status_, *conversationTitle_;
    QPlainTextEdit *question_, *trace_;
    QFont chatFont_;
    QStackedWidget *results_;
    QWidget *empty_;
    QScrollArea *transcriptScroll_;
    QVBoxLayout *transcriptLayout_;
    QWidget *pendingCard_ = nullptr;
    bool followTranscript_ = true;
    QTextBrowser *pendingReply_ = nullptr;
    QLabel *streamStatus_ = nullptr;
    QTimer *renderTimer_;
    QCheckBox *includeSelection_, *includeCurrentSql_, *includeSchema_, *includeHistory_, *includeError_, *includeResult_, *keepHistory_;
    quesail::ui::ContextSelect *mode_, *modelPicker_;
    QLabel *attachmentsLabel_;
    QWidget *editorAttachmentRow_;
    QLabel *editorAttachmentLabel_;
    QTimer *refreshTimer_;
    int selectedTurn_ = -1;
    QFrame *historyPopup_ = nullptr;
    QLineEdit *historySearch_;
    QListWidget *historyList_;
    QPushButton *historyButton_, *expandButton_;
    QHash<QString, QString> requestModels_, requestReasoning_;
    QPushButton *contextPicker_, *preview_, *send_, *stop_, *clear_, *newChat_, *attach_, *export_;
    QAction *sendShortcut_ = nullptr;
};
