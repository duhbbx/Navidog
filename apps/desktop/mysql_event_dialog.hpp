#pragma once

#include "components.hpp"
#include "event_workspace.hpp"
#include "navidog/mysql_event_design.hpp"

class SqlEditor;
class SqlReadOnlyView;
class QStackedWidget;
namespace navidog { class QueryService; }

class MysqlEventPane final : public EventEditorPane {
public:
    MysqlEventPane(navidog::ConnectionProfile, navidog::MysqlEventDefinition,
                   navidog::QueryService &, EventProfileProvider = {}, QWidget *parent = nullptr);
    QJsonObject sessionState() const override;
    void restoreDraft(const QJsonObject &);
    static navidog::MysqlEventDefinition restoredDefinition(const QJsonObject &);
    bool hasDraftChanges() const override;
    bool isSaving() const override { return saving_; }

private:
    navidog::ConnectionProfile profile_;
    navidog::MysqlEventDefinition original_;
    navidog::QueryService &service_;
    EventProfileProvider authenticate_;
    QString requestId_;
    navidog::ui::TextInput *name_, *comment_, *interval_, *executeAt_, *starts_, *ends_;
    navidog::ui::Select *schedule_, *unit_, *completion_, *status_;
    QStackedWidget *scheduleFields_;
    SqlEditor *body_;
    SqlReadOnlyView *preview_;
    QTabWidget *tabs_;
    QLabel *feedback_;
    navidog::ui::FormButtons *buttons_;
    navidog::ui::Button *copy_;
    bool saving_ = false, saved_ = false;

    navidog::MysqlEventDraft draft() const;
    void updatePreview();
    void save();
};
