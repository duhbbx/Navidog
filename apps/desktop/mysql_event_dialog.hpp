#pragma once

#include "components.hpp"
#include "event_workspace.hpp"
#include "quesail/mysql_event_design.hpp"

class SqlEditor;
class SqlReadOnlyView;
class QStackedWidget;
namespace quesail { class QueryService; }

class MysqlEventPane final : public EventEditorPane {
public:
    MysqlEventPane(quesail::ConnectionProfile, quesail::MysqlEventDefinition,
                   quesail::QueryService &, EventProfileProvider = {}, QWidget *parent = nullptr);
    QJsonObject sessionState() const override;
    void restoreDraft(const QJsonObject &);
    static quesail::MysqlEventDefinition restoredDefinition(const QJsonObject &);
    bool hasDraftChanges() const override;
    bool isSaving() const override { return saving_; }

private:
    quesail::ConnectionProfile profile_;
    quesail::MysqlEventDefinition original_;
    quesail::QueryService &service_;
    EventProfileProvider authenticate_;
    QString requestId_;
    quesail::ui::TextInput *name_, *comment_, *interval_, *executeAt_, *starts_, *ends_;
    quesail::ui::Select *schedule_, *unit_, *completion_, *status_;
    QStackedWidget *scheduleFields_;
    SqlEditor *body_;
    SqlReadOnlyView *preview_;
    QTabWidget *tabs_;
    QLabel *feedback_;
    quesail::ui::FormButtons *buttons_;
    quesail::ui::Button *copy_;
    bool saving_ = false, saved_ = false;

    quesail::MysqlEventDraft draft() const;
    void updatePreview();
    void save();
};
