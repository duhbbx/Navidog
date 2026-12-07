#pragma once
#include "components.hpp"
#include "export_paths.hpp"
#include "quesail/table_actions.hpp"
class TableReportDialog final : public quesail::ui::Dialog {
public:
    TableReportDialog(const quesail::TableTask&,const quesail::TableTaskResult&,QWidget* parent=nullptr,
                      quesail::ui::ExportContext context={});
};
