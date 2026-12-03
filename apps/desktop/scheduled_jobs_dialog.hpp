#pragma once

#include "components.hpp"
#include "event_workspace.hpp"
#include "navidog/query_service.hpp"

class QStandardItemModel;
class SqlEditor;
class SqlReadOnlyView;

class ScheduledJobsPane final : public WorkspacePane {
public:
    ScheduledJobsPane(navidog::ConnectionProfile, navidog::QueryService &, EventProfileProvider,
                      QWidget *parent = nullptr);
    void refresh();
    QJsonObject sessionState() const override;
    std::function<void(const navidog::ScheduledJob &)> editRequested;

private:
    navidog::ConnectionProfile profile_;
    navidog::QueryService &service_;
    EventProfileProvider authenticate_;
    QVector<navidog::ScheduledJob> jobs_;
    navidog::ScheduledJobAction pending_ = navidog::ScheduledJobAction::List;
    QString requestId_;
    bool busy_ = false, loaded_ = false;
    QTableView *table_;
    QStandardItemModel *model_;
    QLabel *feedback_;
    navidog::ui::Button *create_, *edit_, *toggle_, *remove_, *reload_;

    void setJobs(QVector<navidog::ScheduledJob>, bool truncated);
    void submit(navidog::ScheduledJobRequest);
    void completed(const navidog::ScheduledJobResult &);
    void updateButtons();
    void requestControl(navidog::ScheduledJobAction);
    navidog::ScheduledJob currentJob() const;
};

class ScheduledJobEditor final : public EventEditorPane {
public:
    ScheduledJobEditor(navidog::ConnectionProfile, navidog::ScheduledJob, navidog::QueryService &,
                       EventProfileProvider, QWidget *parent = nullptr);
    bool hasDraftChanges() const override;
    bool isSaving() const override { return saving_; }
    QJsonObject sessionState() const override;
    void restoreDraft(const QJsonObject &);
    static navidog::ScheduledJob restoredJob(const QJsonObject &);

private:
    navidog::ConnectionProfile profile_;
    navidog::QueryService &service_;
    EventProfileProvider authenticate_;
    navidog::ScheduledJob original_;
    QString requestId_;
    QJsonObject initialFields_;
    bool saving_ = false, saved_ = false;
    QTabWidget *editor_;
    QLabel *feedback_ = nullptr;
    navidog::ui::Button *copy_;
    navidog::ui::PushButton *save_, *back_;
    navidog::ui::TextInput *name_, *database_, *schedule_, *start_, *end_, *comment_;
    navidog::ui::TextInput *program_, *programSchema_;
    navidog::ui::CheckBox *enabled_, *preserve_;
    navidog::ui::Select *frequency_;
    navidog::ui::NumberInput *days_, *runs_;
    SqlEditor *body_;
    SqlReadOnlyView *preview_;

    QWidget *createEditor();
    void loadFields(const navidog::ScheduledJob &);
    void updatePreview();
    void save();
    navidog::ScheduledJobRequest editRequest() const;
};
