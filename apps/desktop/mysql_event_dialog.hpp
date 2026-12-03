#pragma once

#include "components.hpp"
#include "navidog/mysql_event_design.hpp"

class SqlEditor;
class SqlReadOnlyView;
class QStackedWidget;
namespace navidog { class QueryService; }

class MysqlEventDialog final : public navidog::ui::Dialog {
public:
    MysqlEventDialog(navidog::ConnectionProfile, navidog::MysqlEventDefinition,
                     navidog::QueryService &, QWidget *parent = nullptr);
    void reject() override;

private:
    navidog::ConnectionProfile profile_;
    navidog::MysqlEventDefinition original_;
    navidog::QueryService &service_;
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
    bool saving_ = false;

    navidog::MysqlEventDraft draft() const;
    void updatePreview();
    void save();
};
