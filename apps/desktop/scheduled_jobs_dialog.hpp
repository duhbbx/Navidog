#pragma once

#include "components.hpp"
#include "event_workspace.hpp"
#include "quesail/query_service.hpp"

class QStandardItemModel;
class SqlEditor;
class SqlReadOnlyView;

class ScheduledJobsPane final : public WorkspacePane {
public:
    ScheduledJobsPane(quesail::ConnectionProfile, quesail::QueryService &, EventProfileProvider,
                      QWidget *parent = nullptr);
    void refresh();
    QJsonObject sessionState() const override;
    std::function<void(const quesail::ScheduledJob &)> editRequested;

private:
    quesail::ConnectionProfile profile_;
    quesail::QueryService &service_;
    EventProfileProvider authenticate_;
    QVector<quesail::ScheduledJob> jobs_;
    quesail::ScheduledJobAction pending_ = quesail::ScheduledJobAction::List;
    QString requestId_;
    bool busy_ = false, loaded_ = false;
    QTableView *table_;
    QStandardItemModel *model_;
    QLabel *feedback_;
    quesail::ui::Button *create_, *edit_, *toggle_, *remove_, *reload_;

    void setJobs(QVector<quesail::ScheduledJob>, bool truncated);
    void submit(quesail::ScheduledJobRequest);
    void completed(const quesail::ScheduledJobResult &);
    void updateButtons();
    void requestControl(quesail::ScheduledJobAction);
    quesail::ScheduledJob currentJob() const;
};

class ScheduledJobEditor final : public EventEditorPane {
public:
    ScheduledJobEditor(quesail::ConnectionProfile, quesail::ScheduledJob, quesail::QueryService &,
                       EventProfileProvider, QWidget *parent = nullptr);
    bool hasDraftChanges() const override;
    bool isSaving() const override { return saving_; }
    QJsonObject sessionState() const override;
    void restoreDraft(const QJsonObject &);
    static quesail::ScheduledJob restoredJob(const QJsonObject &);

private:
    quesail::ConnectionProfile profile_;
    quesail::QueryService &service_;
    EventProfileProvider authenticate_;
    quesail::ScheduledJob original_;
    QString requestId_;
    QJsonObject initialFields_;
    bool saving_ = false, saved_ = false;
    QTabWidget *editor_;
    QLabel *feedback_ = nullptr;
    quesail::ui::Button *copy_;
    quesail::ui::PushButton *save_, *back_;
    quesail::ui::TextInput *name_, *database_, *schedule_, *start_, *end_, *comment_;
    quesail::ui::TextInput *program_, *programSchema_;
    quesail::ui::CheckBox *enabled_, *preserve_;
    quesail::ui::Select *frequency_;
    quesail::ui::NumberInput *days_, *runs_;
    SqlEditor *body_;
    SqlReadOnlyView *preview_;

    QWidget *createEditor();
    void loadFields(const quesail::ScheduledJob &);
    void updatePreview();
    void save();
    quesail::ScheduledJobRequest editRequest() const;
};
