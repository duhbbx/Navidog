#pragma once

#include "quesail/metadata_cache.hpp"
#include <QDockWidget>
#include <functional>

class QLabel;
class QPlainTextEdit;
class QPushButton;
class QCheckBox;
class QComboBox;
namespace quesail { class AiCompletion; }

struct AiQueryContext {
    QString profileId, profileName, identity, database, schema, selection;
    quesail::DatabaseKind driver = quesail::DatabaseKind::Unknown;
    quesail::MetadataSnapshotPtr metadata;
};

class AiAssistant final : public QDockWidget {
public:
    using Context = std::function<AiQueryContext()>;
    using Profiles = std::function<QVector<quesail::ConnectionProfile>()>;
    using OpenDraft = std::function<bool(const AiQueryContext &, const QString &)>;

    AiAssistant(const QString &directory, Context context, Profiles profiles, OpenDraft openDraft,
                QWidget *parent);
    void refreshContext();

private:
    QWidget *createQuestionPage();
    QWidget *createToolsPage();
    void showModelSettings();
    void showPermissions();
    void showRequestPreview();
    void send();
    void setBusy(bool);
    void displayTurn(int index);
    bool canAttachHistory(const AiQueryContext &context) const;
    QJsonArray messages(const AiQueryContext &context) const;

    QString directory_, endpoint_, model_, draft_, visibleContext_;
    QByteArray sessionKey_;
    Context context_;
    Profiles profiles_;
    OpenDraft openDraft_;
    struct Turn {
        AiQueryContext context;
        QString endpoint, model, question, answer;
    };
    QVector<Turn> turns_;
    std::optional<Turn> pending_;
    AiQueryContext draftContext_;
    quesail::AiCompletion *client_;
    QLabel *modelLabel_, *contextLabel_, *status_, *toolsStatus_;
    QPlainTextEdit *question_, *answer_;
    QCheckBox *includeSelection_, *includeSchema_, *includeHistory_;
    QComboBox *history_;
    QPushButton *preview_, *send_, *stop_, *openSql_;
    QAction *sendShortcut_ = nullptr;
};
