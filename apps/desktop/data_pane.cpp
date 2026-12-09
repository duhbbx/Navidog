#include "quesail/materialize.hpp"
#include "quesail/questdb.hpp"
#include "quesail/risingwave.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/olap_workbench.hpp"
#include "data_pane.hpp"
#include "components.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/query_service.hpp"
#include "result_grid.hpp"
#include "result_model.hpp"
#include <QActionGroup>
#include <QTableView>
#include <QHeaderView>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QColor>
#include <QFont>
#include <QFontDatabase>
#include <QStyledItemDelegate>
#include <QMenu>
#include "message_dialog.hpp"
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QShortcut>
#include <QClipboard>
#include <QApplication>
#include <QSignalBlocker>
#include <QSet>
#include <QScopeGuard>
#include <QUuid>
#include <algorithm>
#include <utility>
namespace {
bool nullValue(const QVariant& v){return !v.isValid() || v.isNull();}
bool sameValue(const QVariant& a,const QVariant& b){return nullValue(a)||nullValue(b)?nullValue(a)&&nullValue(b):a.userType()==b.userType() && a==b;}
bool binary(const quesail::TableColumn& column) {
    const auto type = column.type.section('(', 0, 0).trimmed().toUpper();
    const bool blob = type.contains("BLOB") && type != "BLOB SUB_TYPE 1" && type != "BLOB SUB_TYPE TEXT";
    return blob || type == "BYTEA" || type == "BINARY" || type == "VARBINARY" || type == "IMAGE" ||
        column.type.endsWith("FOR BIT DATA", Qt::CaseInsensitive);
}
using Filter = quesail::DataFilter;
const QVector<QPair<QString, Filter>>& filterOperations() {
    static const QVector<QPair<QString, Filter>> operations{
        {"等于", Filter::Equal}, {"不等于", Filter::NotEqual}, {"包含", Filter::Contains},
        {"开头匹配", Filter::StartsWith}, {"小于", Filter::Less}, {"小于等于", Filter::AtMost},
        {"大于", Filter::Greater}, {"大于等于", Filter::AtLeast},
        {"为 NULL", Filter::IsNull}, {"非 NULL", Filter::IsNotNull}
    };
    return operations;
}

bool filterNeedsValue(Filter operation) {
    return operation != Filter::None && operation != Filter::IsNull && operation != Filter::IsNotNull;
}

QVector<quesail::DataSortTerm> selectedOrder(const quesail::DataPageRequest& request,
                                             const quesail::TableDefinition& schema) {
    if (!request.order.isEmpty())
        return request.order;
    if (request.sortColumn >= 0 && request.sortColumn < schema.columns.size())
        return {{schema.columns[request.sortColumn].name, request.descending}};
    return {};
}

class DataCriteriaDialog final : public quesail::ui::Dialog {
public:
    DataCriteriaDialog(const quesail::TableDefinition& schema, quesail::DataPageRequest request,
                       quesail::DatabaseKind driver, QWidget* parent)
        : Dialog(parent), request_(std::move(request)), driver_(driver),
          iotdbTable_(schema.node.tableProperties.value("iotdbTable",true).toBool()), cql_(quesail::isCqlFamily(driver)) {
        namespace ui = quesail::ui;
        using Icon = ui::QuickActionIcon;
        for (const auto& field : schema.columns) {
            if (!cql_ || quesail::cqlDataFilterColumn(schema, field.name)) filterFields_ << field.name;
            if (!cql_ || quesail::cqlDataSortColumn(schema, field.name)) sortFields_ << field.name;
        }
        cqlPartition_ = schema.node.tableProperties.value("cqlPartitionFields").toStringList();
        setObjectName("dataCriteriaDialog");
        setWindowTitle("筛选与排序");
        resize(720, 500);
        auto* outer = new QVBoxLayout(this);
        outer->setContentsMargins(16, 14, 16, 12);
        auto* scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        outer->addWidget(scroll, 1);
        auto* body = new QWidget;
        auto* layout = new QVBoxLayout(body);
        layout->setContentsMargins(0, 0, 4, 0);
        scroll->setWidget(body);
        if (cql_) {
            auto* hint = new QLabel("为每个分区键设置等于条件。聚簇键可在同一分区内筛选范围与排序。");
            hint->setWordWrap(true);
            layout->addWidget(hint);
        }
        auto* filterHeader = new QHBoxLayout;
        filterHeader->addWidget(new QLabel("筛选条件"));
        filterHeader->addStretch();
        mode_ = new ui::Select;
        mode_->setObjectName("dataCriteriaMatch");
        mode_->setAccessibleName("条件匹配方式");
        mode_->addItems({"满足所有条件（AND）", "满足任一条件（OR）"});
        mode_->setCurrentIndex(request_.matchAny ? 1 : 0);
        filterHeader->addWidget(mode_);
        auto* whereMode = new ui::CheckBox("自定义 WHERE");
        whereMode->setObjectName("useCustomDataWhere");
        whereMode_ = whereMode;
        filterHeader->addWidget(whereMode_);
        layout->addLayout(filterHeader);
        auto* guidedWidget = new QWidget;
        auto* guided = new QVBoxLayout(guidedWidget);
        guided->setContentsMargins(0, 0, 0, 0);
        filterRows_ = new QVBoxLayout;
        guided->addLayout(filterRows_);
        addFilter_ = new ui::Button("添加条件", "addDataCondition", Icon::Add);
        guided->addWidget(addFilter_, 0, Qt::AlignLeft);
        layout->addWidget(guidedWidget);
        where_ = new ui::MultiLineInput;
        where_->setObjectName("customDataWhere");
        where_->setAccessibleName("自定义 WHERE 条件");
        where_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        where_->setPlaceholderText(cql_ ? "例如 partition_id = 42 AND event_id >= 10" :
            "例如 status = 'active' AND qty > 0");
        where_->setPlainText(request_.filterExpression);
        where_->setFixedHeight(120);
        layout->addWidget(where_);
        const auto switchMode = [this, guidedWidget](bool raw) {
            guidedWidget->setVisible(!raw);
            mode_->setVisible(!raw && !cql_);
            where_->setVisible(raw);
        };
        connect(whereMode_, &QCheckBox::toggled, this, switchMode);
        whereMode_->setChecked(!request_.filterExpression.isEmpty());
        switchMode(whereMode_->isChecked());

        auto* sortHeading = new QLabel("排序优先级");
        sortHeading->setContentsMargins(0, 8, 0, 0);
        layout->addWidget(sortHeading);
        sortRows_ = new QVBoxLayout;
        layout->addLayout(sortRows_);
        addSort_ = new ui::Button("添加排序字段", "addDataOrdering", Icon::Add);
        layout->addWidget(addSort_, 0, Qt::AlignLeft);
        layout->addStretch();

        const auto& initial = request_;
        auto filters = initial.filters;
        if (filters.isEmpty() && initial.filter != Filter::None &&
            initial.filterColumn >= 0 && initial.filterColumn < schema.columns.size())
            filters << quesail::DataFilterTerm{schema.columns.at(initial.filterColumn).name, initial.filter, initial.filterValue};
        for (const auto& filter : filters)
            addFilter(filter);
        for (const auto& sort : selectedOrder(initial, schema))
            addSort(sort);
        connect(addFilter_, &QToolButton::clicked, this, [this] { addFilter({}); });
        connect(addSort_, &QToolButton::clicked, this, [this] { addSort({}); });

        feedback_ = new QLabel;
        feedback_->setTextFormat(Qt::PlainText);
        feedback_->setWordWrap(true);
        feedback_->setStyleSheet("color: #9b2828;");
        feedback_->hide();
        outer->addWidget(feedback_);
        auto* buttons = new QDialogButtonBox(this);
        const auto clear = buttons->addButton("清除配置", QDialogButtonBox::ResetRole);
        buttons->addButton("取消", QDialogButtonBox::RejectRole);
        auto* apply = buttons->addButton("应用", QDialogButtonBox::AcceptRole);
        apply->setObjectName("applyDataCriteria");
        outer->addWidget(buttons);
        connect(clear, &QPushButton::clicked, this, [this] {
            for (const auto& row : filters_) delete row.widget;
            for (const auto& row : sorts_) delete row.widget;
            filters_.clear();
            sorts_.clear();
            where_->clear();
            whereMode_->setChecked(false);
            updateButtons();
        });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(buttons, &QDialogButtonBox::accepted, this, [this] { applyCriteria(); });
        updateButtons();
    }

    quesail::DataPageRequest request() const { return request_; }

private:
    struct Rule {
        QWidget* widget;
        quesail::ui::Select* field;
        quesail::ui::Select* op;
        QLineEdit* value;
    };
    quesail::DataPageRequest request_;
    quesail::DatabaseKind driver_;
    const bool iotdbTable_;
    bool cql_;
    QStringList filterFields_, sortFields_, cqlPartition_;
    QVBoxLayout *filterRows_, *sortRows_;
    QToolButton *addFilter_, *addSort_;
    quesail::ui::Select* mode_;
    QCheckBox* whereMode_;
    QPlainTextEdit* where_;
    QLabel* feedback_;
    QVector<Rule> filters_, sorts_;

    Rule row(const QString& field, const QStringList& fields, const char* objectName, const char* fieldLabel) {
        auto* widget = new QWidget;
        widget->setObjectName(objectName);
        auto* controls = new QHBoxLayout(widget);
        controls->setContentsMargins(0, 0, 0, 0);
        controls->setSpacing(5);
        auto* column = new quesail::ui::Select;
        column->setObjectName("dataCriteriaField");
        column->setAccessibleName(fieldLabel);
        column->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        column->setMinimumContentsLength(12);
        for (const auto& choice : fields)
            column->addItem(choice, choice);
        if (!field.isEmpty() && !fields.contains(field))
            column->addItem(field + "（已不存在）", field);
        if (!field.isEmpty())
            column->setCurrentIndex(column->findData(field));
        controls->addWidget(column, 1);
        auto* op = new quesail::ui::Select;
        op->setObjectName("dataCriteriaOperation");
        controls->addWidget(op);
        return {widget, column, op, nullptr};
    }

    void addFilter(const quesail::DataFilterTerm& initial) {
        if (filterFields_.isEmpty() || filters_.size() >= quesail::maxDataFilterTerms)
            return;
        auto filter = row(initial.column, filterFields_, "dataConditionRow", "筛选字段");
        const auto operations = [this, filter](Filter preferred) {
            filter.op->clear();
            const bool partition = cqlPartition_.contains(filter.field->currentData().toString());
            for (const auto& [label, op] : filterOperations()) {
                const bool range = op == Filter::Less || op == Filter::AtMost || op == Filter::Greater || op == Filter::AtLeast;
                if (!cql_ || op == Filter::Equal || (!partition && range))
                    filter.op->addItem(label, int(op));
            }
            filter.op->setCurrentIndex(qMax(0, filter.op->findData(int(preferred))));
        };
        operations(initial.operation);
        if (cql_) connect(filter.field, qOverload<int>(&QComboBox::currentIndexChanged), filter.widget, [filter, operations] {
            operations(static_cast<Filter>(filter.op->currentData().toInt()));
        });
        filter.op->setAccessibleName("筛选运算符");
        auto* controls = static_cast<QHBoxLayout*>(filter.widget->layout());
        filter.value = new quesail::ui::TextInput;
        filter.value->setObjectName("dataCriteriaValue");
        filter.value->setPlaceholderText("筛选值");
        filter.value->setAccessibleName("筛选值");
        filter.value->setText(initial.value.toString());
        controls->addWidget(filter.value, 2);
        const auto valueEnabled = [filter] {
            filter.value->setEnabled(filterNeedsValue(static_cast<Filter>(filter.op->currentData().toInt())));
        };
        connect(filter.op, qOverload<int>(&QComboBox::currentIndexChanged), filter.value, valueEnabled);
        valueEnabled();
        addRemoveButton(filter, filters_, filterRows_);
        filters_ << filter;
        filterRows_->addWidget(filter.widget);
        updateButtons();
    }

    void addSort(const quesail::DataSortTerm& initial) {
        if (sortFields_.isEmpty() || sorts_.size() >= quesail::maxDataSortTerms)
            return;
        auto sort = row(initial.column, sortFields_, "dataOrderingRow", "排序字段");
        sort.op->setAccessibleName("排序方向");
        sort.op->addItems({"升序", "降序"});
        sort.op->setCurrentIndex(initial.descending ? 1 : 0);
        auto* controls = static_cast<QHBoxLayout*>(sort.widget->layout());
        using Icon = quesail::ui::QuickActionIcon;
        for (const int delta : {-1, 1}) {
            auto* move = new quesail::ui::Button(delta < 0 ? "上移" : "下移",
                delta < 0 ? "moveDataOrderUp" : "moveDataOrderDown", delta < 0 ? Icon::Up : Icon::Down);
            controls->addWidget(move);
            connect(move, &QToolButton::clicked, this, [this, widget = sort.widget, delta] {
                const auto from = sortRows_->indexOf(widget);
                const auto to = from + delta;
                if (from < 0 || to < 0 || to >= sorts_.size()) return;
                sorts_.move(from, to);
                sortRows_->removeWidget(widget);
                sortRows_->insertWidget(to, widget);
                updateButtons();
            });
        }
        addRemoveButton(sort, sorts_, sortRows_);
        sorts_ << sort;
        sortRows_->addWidget(sort.widget);
        updateButtons();
    }

    void addRemoveButton(const Rule& rule, QVector<Rule>& rules, QVBoxLayout* layout) {
        auto* remove = new quesail::ui::Button("移除", "removeDataCriterion", quesail::ui::QuickActionIcon::Remove);
        rule.widget->layout()->addWidget(remove);
        connect(remove, &QToolButton::clicked, this, [this, &rules, layout, widget = rule.widget] {
            const auto it = std::find_if(rules.begin(), rules.end(), [widget](const auto& row) { return row.widget == widget; });
            if (it != rules.end()) rules.erase(it);
            widget->hide();
            layout->removeWidget(widget);
            widget->deleteLater();
            updateButtons();
        });
    }

    void updateButtons() {
        addFilter_->setEnabled(!filterFields_.isEmpty() && filters_.size() < quesail::maxDataFilterTerms);
        addSort_->setEnabled(!sortFields_.isEmpty() && sorts_.size() < quesail::maxDataSortTerms);
        for (int i = 0; i < sorts_.size(); ++i) {
            sorts_[i].widget->findChild<QToolButton*>("moveDataOrderUp")->setEnabled(i > 0);
            sorts_[i].widget->findChild<QToolButton*>("moveDataOrderDown")->setEnabled(i + 1 < sorts_.size());
        }
    }

    void applyCriteria() {
        QVector<quesail::DataFilterTerm> filters;
        QVector<quesail::DataSortTerm> order;
        QSet<QString> sorted;
        const auto notify = [this](const QString& message) { feedback_->setText(message); feedback_->show(); };
        QString expression;
        if (whereMode_->isChecked()) {
            try {
                expression = quesail::dataWhereExpression(driver_, where_->toPlainText(),iotdbTable_);
            } catch (const std::exception& error) {
                notify(QString::fromUtf8(error.what()));
                where_->setFocus();
                return;
            }
        }
        for (const auto& filter : filters_) {
            const auto name = filter.field->currentData().toString();
            if (expression.isEmpty() && !filterFields_.contains(name)) {
                notify("筛选条件中有字段已不存在，请重新选择。");
                return;
            }
            filters << quesail::DataFilterTerm{name, static_cast<Filter>(filter.op->currentData().toInt()),
                                              filter.value->text()};
        }
        for (const auto& sort : sorts_) {
            const auto name = sort.field->currentData().toString();
            if (!sortFields_.contains(name) || sorted.contains(name)) {
                notify("排序字段必须存在，且每个字段只能使用一次。");
                return;
            }
            sorted.insert(name);
            order << quesail::DataSortTerm{name, sort.op->currentIndex() == 1};
        }
        request_.filters = std::move(filters);
        request_.filterExpression = std::move(expression);
        request_.order = std::move(order);
        request_.matchAny = !cql_ && mode_->currentIndex() == 1;
        request_.filterColumn = request_.sortColumn = -1;
        request_.filter = Filter::None;
        request_.filterValue.clear();
        request_.descending = false;
        request_.offset = 0;
        request_.afterKey.clear();
        request_.cqlCursor.clear();
        accept();
    }
};

class CellDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QWidget* createEditor(QWidget* parent,const QStyleOptionViewItem&,const QModelIndex&)const override{return new quesail::ui::TextInput(parent);}
    void setEditorData(QWidget* editor,const QModelIndex& index)const override{static_cast<QLineEdit*>(editor)->setText(index.data(Qt::EditRole).toString());}
    void setModelData(QWidget* editor,QAbstractItemModel* model,const QModelIndex& index)const override{model->setData(index,static_cast<QLineEdit*>(editor)->text());}
};

void appendDataEditActions(QMenu& menu, DataGridModel& model, const QModelIndex& index,
                           quesail::DatabaseKind driver) {
    if (!(index.flags() & Qt::ItemIsEditable)) return;
    using Icon = quesail::ui::QuickActionIcon;
    if (driver != quesail::DatabaseKind::ManticoreSearch)
        quesail::ui::addIconAction(menu, Icon::Erase, "设为 NULL", &model,
                                  [&model, index] { model.setData(index, QVariant{}); });
    quesail::ui::addIconAction(menu, Icon::Undo, "还原单元格", &model,
                              [&model, index] { model.restoreCell(index); });
    if (model.canUseDefault(index))
        quesail::ui::addIconAction(menu, Icon::Check, "使用默认值", &model,
                                  [&model, index] { model.useDefault(index); });
}

QVector<int> selectedDataRows(const QTableView& grid) {
    QSet<int> rows;
    for (const auto& range : grid.selectionModel()->selection())
        for (int row = range.top(); row <= range.bottom(); ++row)
            rows.insert(row);
    if (rows.isEmpty() && grid.currentIndex().isValid())
        rows.insert(grid.currentIndex().row());
    return QVector<int>(rows.cbegin(), rows.cend());
}
}

CachedQueryRowsEditor::CachedQueryRowsEditor(quesail::ui::ObjectGrid& grid, const ResultModel& result,
                                           quesail::QueryService& service, const quesail::ConnectionProfile& profile,
                                           const quesail::EditableQuerySnapshot& snapshot,
                                           ResolveProfile resolveProfile)
    : grid_(grid), service_(service), driver_(profile.driver), resolveProfile_(std::move(resolveProfile)),
      model_(new DataGridModel(this)) {
    namespace ui = quesail::ui;
    using Icon = ui::QuickActionIcon;
    setObjectName("queryResultEditor");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* strip = new ui::OverflowStrip;
    strip->setObjectName("queryResultEditToolbar");
    strip->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    auto* tools = strip->row();
    insert_ = new ui::Button("新增记录", "insertCachedQueryRow", Icon::Add);
    const bool quest = driver_ == quesail::DatabaseKind::QuestDb;
    remove_ = new ui::Button(quest ? "移除新增草稿" : "删除所选行", "deleteCachedQueryRows", Icon::Remove);
    commit_ = new ui::Button("提交修改", "commitCachedQueryRows", Icon::Check);
    ui::setButtonIcon(commit_, Icon::Check, Qt::white);
    commit_->setProperty("primary", true);
    discard_ = new ui::Button("放弃修改", "discardCachedQueryRows", Icon::Undo);
    stop_ = new ui::Button("停止", "stopCachedQueryCommit", Icon::Stop);
    close_ = new ui::Button("退出编辑", "closeCachedQueryRows", Icon::Close);
    for (auto* button : {insert_, remove_, commit_, discard_, stop_})
        tools->addWidget(button);
    tools->addStretch();
    tools->addWidget(close_);
    strip->complete({insert_, remove_, commit_, discard_, stop_, close_});
    layout->addWidget(strip);
    status_ = new QLabel(QString("直接编辑当前结果。新增记录写入 %1，提交时会核对原记录。")
                             .arg(snapshot.table.node.object));
    status_->setObjectName("queryResultEditStatus");
    status_->setTextFormat(Qt::PlainText);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    status_->setWordWrap(true);
    status_->setContentsMargins(10, 3, 10, 4);
    layout->addWidget(status_);

    quesail::DataPageResult page;
    page.schema = snapshot.table;
    page.result = result.displayedResult();
    if (!snapshot.versions.isEmpty())
        for (int row = 0; row < result.rowCount(); ++row)
            page.versions << snapshot.versions.value(result.sourceRow(row));
    const auto& table = page.schema;
    const bool trino = driver_ == quesail::DatabaseKind::Dremio || quesail::isTrinoFamily(driver_);
    const bool streaming = quesail::isStreamingSql(driver_);
    page.editable = !(quest || trino || streaming);
    if (driver_ == quesail::DatabaseKind::RisingWave) {
        page.canInsertSingleRow = quesail::canInsertRisingWaveRows(profile, table);
        page.canUpdateSingleRow = quesail::canChangeRisingWaveRows(profile, table);
    } else if (driver_ == quesail::DatabaseKind::Materialize) {
        page.canInsertSingleRow = page.canUpdateSingleRow = quesail::canEditMaterializeRows(profile, table);
    }
    if (trino) {
        page.canInsertSingleRow = table.node.tableProperties.contains("trinoIcebergVersion") ||
            table.node.tableProperties.contains("prestoDataDdl") ||
            table.node.tableProperties.value("dremioIceberg").toBool();
        page.canUpdateSingleRow = table.node.tableProperties.contains("dremioSnapshot") ||
            (driver_ == quesail::DatabaseKind::Trino && page.canInsertSingleRow &&
             snapshot.versions.size() == result.result().rows.size());
    }
    if (quest) {
        page.canInsertSingleRow = quesail::canInsertQuestDbRows(profile, table);
        page.canUpdateSingleRow = quesail::canUpdateQuestDbRow(profile, table);
    }
    model_->setPage(page);
    connect(insert_, &QToolButton::clicked, this, [this] {
        const int row = model_->rowCount();
        model_->addRow();
        if (model_->rowCount() == row) return;
        for (int column = 0; column < model_->columnCount(); ++column) {
            const auto index = model_->index(row, column);
            if (!grid_.isColumnHidden(column) && (index.flags() & Qt::ItemIsEditable)) {
                grid_.setCurrentIndex(index);
                grid_.scrollTo(index);
                grid_.setFocus();
                return;
            }
        }
        grid_.scrollToBottom();
    });
    connect(remove_, &QToolButton::clicked, this, [this] { model_->deleteRows(selectedRows()); });
    connect(discard_, &QToolButton::clicked, this, [this] {
        model_->discard();
        if (!stale_) status_->setText("已放弃未提交的修改。");
    });
    connect(commit_, &QToolButton::clicked, this, &CachedQueryRowsEditor::commit);
    connect(close_, &QToolButton::clicked, this, [this] {
        finishCellEditing();
        if (!dirty() && !busy()) emit closed(stale_ ? status_->text() : QString{}, stale_);
    });
    connect(stop_, &QToolButton::clicked, this, [this] {
        if (requestId_.isEmpty()) return;
        service_.cancel();
        status_->setText("正在停止提交…");
    });
    connect(model_, &DataGridModel::pendingChanged, this, &CachedQueryRowsEditor::updateActions);
    connect(&service_, &quesail::QueryService::dataCommitCompleted, this, &CachedQueryRowsEditor::finish);
}

void CachedQueryRowsEditor::attach() {
    grid_.setItemDelegate(new CellDelegate(this));
    connect(grid_.selectionModel(), &QItemSelectionModel::selectionChanged, this, &CachedQueryRowsEditor::updateActions);
    updateActions();
}

QVector<int> CachedQueryRowsEditor::selectedRows() const {
    return selectedDataRows(grid_);
}

void CachedQueryRowsEditor::updateActions() {
    const bool idle = !busy();
    const bool editable = idle && !stale_;
    grid_.setEnabled(idle);
    grid_.setEditTriggers(editable ? QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed
                                   : QAbstractItemView::NoEditTriggers);
    insert_->setEnabled(editable && model_->canAddRow());
    const auto rows = selectedRows();
    bool removable = !rows.isEmpty();
    if (removable && driver_ == quesail::DatabaseKind::QuestDb)
        removable = rows.size() == 1 && model_->rows[rows.front()].state == quesail::DataRowState::Inserted;
    else if (removable && !model_->editable)
        removable = model_->canDeleteStagedRows(rows);
    if (driver_ == quesail::DatabaseKind::Tdengine && !quesail::tdengineCanDelete(model_->schema))
        for (const auto row : rows)
            if (model_->rows[row].state != quesail::DataRowState::Inserted) removable = false;
    remove_->setEnabled(editable && removable);
    const auto state = rows.size() == 1 ? model_->rows[rows.front()].state : quesail::DataRowState::Clean;
    remove_->setText(state == quesail::DataRowState::Inserted || driver_ == quesail::DatabaseKind::QuestDb
        ? QStringLiteral("移除新增草稿") : state == quesail::DataRowState::Deleted
        ? QStringLiteral("撤销删除") : QStringLiteral("删除所选行"));
    commit_->setEnabled(editable && !service_.busy() && dirty());
    discard_->setEnabled(idle && dirty());
    close_->setEnabled(idle && !dirty());
    stop_->setEnabled(!requestId_.isEmpty());
}

void CachedQueryRowsEditor::appendCellActions(QMenu& menu, const QModelIndex& index) {
    if (!busy() && !stale_ && (index.flags() & Qt::ItemIsEditable)) {
        menu.addSeparator();
        appendDataEditActions(menu, *model_, index, driver_);
    }
}

void CachedQueryRowsEditor::finishCellEditing() {
    if (auto* focused = QApplication::focusWidget(); focused && grid_.isAncestorOf(focused))
        grid_.setFocus(Qt::OtherFocusReason);
}

void CachedQueryRowsEditor::invalidate() {
    finishCellEditing();
    stale_ = true;
    status_->setText("查询上下文已变化。请退出编辑并重新运行查询。");
    updateActions();
}

void CachedQueryRowsEditor::commit() {
    finishCellEditing();
    if (busy() || stale_ || !dirty() || service_.busy()) return;
    preparing_ = true;
    const auto ready = qScopeGuard([this] {
        preparing_ = false;
        updateActions();
        emit activityChanged();
    });
    const auto target = resolveProfile_();
    if (stale_ || !target) {
        if (!stale_) status_->setText("连接未就绪，修改仍保留。");
        return;
    }
    const auto id = QUuid::createUuid().toString(QUuid::Id128);
    if (!service_.commitData(*target, model_->schema, model_->changes(), id)) {
        status_->setText("正在执行另一项数据库操作，请稍后重试。");
        return;
    }
    requestId_ = id;
    status_->setText("正在提交结果中的数据修改…");
}

void CachedQueryRowsEditor::finish(const QString& id, const quesail::DataCommitResult& result) {
    if (requestId_ != id) return;
    requestId_.clear();
    if (result.commitUnknown || ((result.cancelled || !result.error.isEmpty()) &&
                                 (result.inserted || result.updated || result.deleted) && !result.rolledBack)) {
        stale_ = true;
        status_->setText(result.error + "\n提交结果需要核对。请退出编辑并重新运行查询。");
    } else if (result.error.isEmpty() && !result.cancelled) {
        emit closed(QString("已提交：新增 %1、修改 %2、删除 %3。重新运行查询可查看最新结果。")
                        .arg(result.inserted).arg(result.updated).arg(result.deleted), true);
        return;
    } else if (result.cancelled) {
        status_->setText("提交已停止，修改仍保留。");
    } else {
        status_->setText(result.error);
    }
    updateActions();
    emit activityChanged();
}

QVariant DataGridModel::data(const QModelIndex& i,int role)const {
    if(!i.isValid() || i.row()>=rows.size() || i.column()>=schema.columns.size())return {};const auto& row=rows[i.row()];const auto& value=row.values[i.column()];bool defaultValue=row.defaulted.contains(i.column()) || (row.state==quesail::DataRowState::Inserted && !row.touched.contains(i.column()));
    if(role==Qt::UserRole)return defaultValue ? QVariant(QStringLiteral("DEFAULT")) : value;
    if(role==Qt::EditRole)return value.userType()==QMetaType::QByteArray?QString::fromLatin1(value.toByteArray().toHex()):value;
    if(role==Qt::DisplayRole || role==Qt::ToolTipRole) {
        if(defaultValue)return QString("DEFAULT");if(nullValue(value))return QString("NULL");if(value.userType()==QMetaType::QByteArray)return QString("[BLOB: %1 bytes]").arg(value.toByteArray().size());auto text=value.toString();auto max=role==Qt::ToolTipRole?1024:150;return text.size()>max?text.left(max)+"…":text;
    }
    if(role==Qt::BackgroundRole){if(row.state==quesail::DataRowState::Deleted)return QColor("#fbe8e6");if(row.state==quesail::DataRowState::Inserted)return QColor("#e7f4ec");if(row.touched.contains(i.column()))return QColor("#fff2ce");}
    if(role==Qt::FontRole && row.state==quesail::DataRowState::Deleted){QFont f;f.setStrikeOut(true);return f;}
    if(role==Qt::ForegroundRole && (defaultValue || nullValue(value)))return QColor("#8291a1");
    return {};
}
QVariant DataGridModel::headerData(int index,Qt::Orientation o,int role)const {
    if(o==Qt::Horizontal && role==Qt::UserRole)return index>=0 && index<schema.columns.size()?QVariant(schema.columns[index].name):QVariant{};
    if(role!=Qt::DisplayRole)return {};
    if(o==Qt::Horizontal){if(index<0 || index>=schema.columns.size())return {};auto c=schema.columns[index];return c.name+"\n"+c.type;}
    if(index<0 || index>=rows.size())return {};auto state=rows[index].state;return QString(state==quesail::DataRowState::Inserted?"+ ":state==quesail::DataRowState::Deleted?"− ":state==quesail::DataRowState::Modified?"● ":"")+QString::number(index+1);
}
Qt::ItemFlags DataGridModel::flags(const QModelIndex& i)const {
    auto flags = QAbstractTableModel::flags(i);
    if (!i.isValid()) return flags;
    using State = quesail::DataRowState;
    const auto& row = rows[i.row()];
    const auto state = row.state;
    const auto& column = schema.columns[i.column()];
    const bool modifyCql = canModifyCqlRow && !column.primaryKey &&
        (state == State::Modified || (state == State::Clean && !pendingCount())) &&
        quesail::canModifyCqlDataRow(schema, row.original);
    const bool updateSingle = canUpdateSingleRow && !quesail::questDbDesignated(column) &&
        (state == State::Modified || (state == State::Clean && !pendingCount()));
    const bool canEdit = (editable && state != State::Deleted) ||
        (canInsertSingleRow && state == State::Inserted) || modifyCql || updateSingle;
    const bool fixedShardKey = state != State::Inserted && column.name == schema.tdSqlShardKey;
    const bool fixedPrimaryKey=state!=State::Inserted && column.primaryKey &&
        (schema.node.tableProperties.contains("risingWaveAppendOnly") ||
         schema.node.tableProperties.value("gbaseEnforcedPrimaryKey").toBool() ||
         schema.node.tableProperties.value("ignite3Transactional").toBool() ||
         schema.node.tableProperties.value("ignite2Transactional").toBool() ||
         schema.node.tableProperties.value("phoenixWritable").toBool());
    const bool fixedTdengine = schema.node.tableProperties.value("tdengineDataGrid").toBool() &&
        (quesail::tdengineTag(column) || (state!=State::Inserted && column.primaryKey));
    const bool fixedSeriesKey=(schema.node.tableProperties.value("iotdbDataGrid").toBool() ||
        schema.node.tableProperties.value("cnosDataGrid").toBool()) &&
        state!=State::Inserted && column.primaryKey;
    if (canEdit && !fixedSeriesKey && !fixedTdengine && !fixedShardKey && !fixedPrimaryKey && column.protectedReason.isEmpty() && column.generatedExpression.isEmpty())
        flags |= Qt::ItemIsEditable;
    return flags;
}
bool DataGridModel::setData(const QModelIndex& i,const QVariant& input,int role) {
    if(role!=Qt::EditRole || !(flags(i)&Qt::ItemIsEditable))return false;auto value=input;
    if(binary(schema.columns[i.column()]) && value.userType()==QMetaType::QString){auto hex=value.toString();hex.remove(' ');if(!QRegularExpression("^(?:[0-9a-fA-F]{2})*$").match(hex).hasMatch())return false;value=QByteArray::fromHex(hex.toLatin1());}
    if(value.userType()==QMetaType::QByteArray?value.toByteArray().size()>65536:value.toString().size()>32768)return false;
    auto& row=rows[i.row()];row.values[i.column()]=value;row.defaulted.remove(i.column());row.touched.insert(i.column());
    if(row.state!=quesail::DataRowState::Inserted){if(sameValue(value,row.original[i.column()]))row.touched.remove(i.column());row.state=row.touched.isEmpty()?quesail::DataRowState::Clean:quesail::DataRowState::Modified;}
    emit dataChanged(i,i);emit headerDataChanged(Qt::Vertical,i.row(),i.row());emit pendingChanged();return true;
}
void DataGridModel::setPage(const quesail::DataPageResult& page){beginResetModel();schema=page.schema;editable=page.editable;canInsertSingleRow=page.canInsertSingleRow;canModifyCqlRow=page.canModifyCqlRow;canUpdateSingleRow=page.canUpdateSingleRow;rows.clear();for(int i=0;i<page.result.rows.size();++i){quesail::DataRowChange row;row.original=row.values=page.result.rows[i];row.version=page.versions.value(i);rows<<row;}endResetModel();emit pendingChanged();}
bool DataGridModel::canAddRow() const {
    const auto pending = pendingCount();
    return (editable && pending < 1000) || (canInsertSingleRow && !pending);
}
void DataGridModel::addRow(){if(!canAddRow())return;int index=rows.size();beginInsertRows({},index,index);quesail::DataRowChange row;row.state=quesail::DataRowState::Inserted;row.values.resize(schema.columns.size());rows<<row;endInsertRows();emit pendingChanged();}
bool DataGridModel::canDeleteStagedRows(const QVector<int>& selection) const {
    if (schema.node.tableProperties.contains("risingWaveAppendOnly")) {
        if (selection.isEmpty() || selection.size()>25) return false;
        if (selection.size()==1 && rows.value(selection.front()).state==quesail::DataRowState::Inserted)
            return true;
        if (!canUpdateSingleRow) return false;
        const QSet<int> selected(selection.cbegin(),selection.cend());
        int count=0;
        for (int i=0;i<rows.size();++i) {
            const auto state=rows[i].state;
            if (state==quesail::DataRowState::Inserted || (state==quesail::DataRowState::Modified && !selected.contains(i)))
                return false;
            if (state==quesail::DataRowState::Deleted || selected.contains(i)) ++count;
        }
        return count<=25;
    }
    const bool dremio=canUpdateSingleRow && schema.node.tableProperties.contains("dremioSnapshot");
    if (dremio || (canInsertSingleRow && schema.node.tableProperties.value("prestoAcidDelete").toBool())) {
        if (selection.isEmpty() || selection.size()>10) return false;
        const QSet<int> selected(selection.cbegin(),selection.cend());
        if (selected.size()==1 && rows.value(selection.front()).state==quesail::DataRowState::Inserted)
            return true;
        int deletes=0;
        using State=quesail::DataRowState;
        for (const auto index : selected)
            if (index<0 || index>=rows.size() || (!dremio && rows[index].version.isEmpty())) return false;
        for (int index=0;index<rows.size();++index) {
            const auto& row=rows[index];
            if (row.state==State::Inserted || row.state==State::Modified) return false;
            if (row.state==State::Deleted || selected.contains(index)) ++deletes;
        }
        return deletes<=10;
    }
    if (canUpdateSingleRow && schema.node.tableProperties.contains("trinoIcebergVersion") &&
        selection.size()==1) {
        const auto index=selection.front();
        if (index<0 || index>=rows.size()) return false;
        const auto& row=rows[index];
        return !row.version.isEmpty() && (row.state!=quesail::DataRowState::Clean || !pendingCount());
    }
    if (selection.isEmpty() || selection.size() > quesail::maxCqlDeleteRows) return false;
    using State = quesail::DataRowState;
    const QSet<int> selected(selection.cbegin(),selection.cend());
    for (const auto index : selected)
        if (index < 0 || index >= rows.size()) return false;
    if (selected.size() == 1) {
        const auto& row = rows[selection.front()];
        if (row.state == State::Inserted) return canInsertSingleRow;
        if (row.state == State::Deleted) return canModifyCqlRow;
    }
    if (!canModifyCqlRow) return false;
    QVector<QVector<QVariant>> originals;
    bool withEdits = false;
    for (int index = 0; index < rows.size(); ++index) {
        const auto& row = rows[index];
        if (row.state == State::Inserted || (row.state == State::Modified && !selected.contains(index)))
            return false;
        if (row.state != State::Deleted && !selected.contains(index)) continue;
        if (!quesail::canModifyCqlDataRow(schema, row.original)) return false;
        originals << row.original;
        withEdits |= !row.touched.isEmpty();
    }
    if (originals.size() == 1) return true;
    return !withEdits && originals.size() <= quesail::maxCqlDeleteRows &&
        quesail::cqlDataRowsSharePartition(schema, originals);
}
void DataGridModel::deleteRows(QVector<int> selection) {
    if ((!editable && !canInsertSingleRow && !canModifyCqlRow && !canUpdateSingleRow) || selection.isEmpty())
        return;
    std::sort(selection.begin(), selection.end(), std::greater<int>{});
    selection.erase(std::unique(selection.begin(), selection.end()), selection.end());
    const bool toggle = selection.size() == 1;
    if (!editable && !canDeleteStagedRows(selection)) return;
    if (schema.node.tableProperties.value("tdengineDataGrid").toBool() && !quesail::tdengineCanDelete(schema) &&
        std::any_of(selection.cbegin(),selection.cend(),[&](int index) {
            return index>=0 && index<rows.size() && rows[index].state!=quesail::DataRowState::Inserted;
        })) return;
    bool changed = false;
    for (int index : selection) {
        if (index < 0 || index >= rows.size())
            continue;
        auto& row = rows[index];
        using State = quesail::DataRowState;
        if (row.state == State::Inserted) {
            beginRemoveRows({}, index, index);
            rows.removeAt(index);
            endRemoveRows();
        } else {
            if (row.state == State::Deleted && !toggle)
                continue;
            row.state = row.state == State::Deleted
                ? (row.touched.isEmpty() ? State::Clean : State::Modified) : State::Deleted;
            emit dataChanged(this->index(index, 0), this->index(index, columnCount() - 1));
            emit headerDataChanged(Qt::Vertical, index, index);
        }
        changed = true;
    }
    if (changed)
        emit pendingChanged();
}
void DataGridModel::restoreCell(const QModelIndex& i){if(!i.isValid() || i.row()>=rows.size())return;auto& row=rows[i.row()];if(row.state==quesail::DataRowState::Inserted){useDefault(i);return;}setData(i,row.original[i.column()]);}
bool DataGridModel::canUseDefault(const QModelIndex& index) const {
    if (!index.isValid() || index.row()>=rows.size() || !(flags(index)&Qt::ItemIsEditable)) return false;
    return rows[index.row()].state==quesail::DataRowState::Inserted ||
        ((schema.node.tableProperties.value("h2Transactional").toBool() ||
          schema.node.tableProperties.value("hsqlTransactional").toBool() ||
          schema.node.tableProperties.value("interSystemsWritable").toBool() ||
          schema.node.tableProperties.value("derbyTransactional").toBool() ||
          schema.node.tableProperties.value("databricksCatalogCommits").toBool() ||
          schema.node.tableProperties.value("verticaWritable").toBool() ||
          schema.node.tableProperties.value("teradataWritable").toBool() ||
          schema.node.tableProperties.value("exasolWritable").toBool() ||
          schema.node.tableProperties.value("gbaseWritable").toBool() ||
          schema.node.tableProperties.value("phoenixWritable").toBool() ||
          schema.node.tableProperties.value("informixWritable").toBool() ||
          schema.node.tableProperties.value("verifiedJdbcWritable").toBool() ||
          schema.node.tableProperties.contains("risingWaveAppendOnly") ||
          schema.node.tableProperties.value("kwdbEngine")=="RELATIONAL" ||
          schema.node.tableProperties.contains("hivePartitionColumns") ||
          schema.node.tableProperties.value("sparkDeltaRowTracking").toBool() ||
          schema.node.tableProperties.value("impalaIcebergV2").toBool() ||
          schema.node.tableProperties.contains("accessLinked")) &&
         !schema.columns[index.column()].defaultExpression.isEmpty()) ||
        (schema.node.tableProperties.contains("manticoreType") && schema.columns[index.column()].name!="id");
}

void DataGridModel::useDefault(const QModelIndex& index) {
    if (!canUseDefault(index)) return;
    auto& row=rows[index.row()];
    if (row.state==quesail::DataRowState::Inserted) row.touched.remove(index.column());
    else {
        row.defaulted.insert(index.column());
        row.touched.insert(index.column());
        row.state=quesail::DataRowState::Modified;
    }
    row.values[index.column()]={};
    emit dataChanged(index,index);
    emit headerDataChanged(Qt::Vertical,index.row(),index.row());
    emit pendingChanged();
}
void DataGridModel::discard(){beginResetModel();for(int i=rows.size()-1;i>=0;--i){if(rows[i].state==quesail::DataRowState::Inserted)rows.removeAt(i);else{rows[i].values=rows[i].original;rows[i].state=quesail::DataRowState::Clean;rows[i].touched.clear();rows[i].defaulted.clear();}}endResetModel();emit pendingChanged();}
int DataGridModel::pendingCount()const{int n=0;for(const auto& row:rows)if(row.state!=quesail::DataRowState::Clean)++n;return n;}
QVector<quesail::DataRowChange> DataGridModel::changes()const{QVector<quesail::DataRowChange> out;for(auto row:rows)if(row.state!=quesail::DataRowState::Clean)out<<row;return out;}
quesail::QueryResult DataGridModel::exportResult()const{quesail::QueryResult result;for(auto c:schema.columns){result.columns<<c.name;result.columnTypes<<c.type;}for(auto row:rows)if(row.state!=quesail::DataRowState::Deleted)result.rows<<row.values;return result;}
DataPane::DataPane(const quesail::ConnectionProfile &p, const quesail::CatalogNode &n,
                   quesail::QueryService &service, ResolveProfile resolveProfile,
                   QWidget *parent)
    : WorkspacePane(parent), service_(service), resolveProfile_(std::move(resolveProfile)),
      exportContext_(quesail::ui::exportContext(p, n.database, n.schema)),
      driver_(p.driver), node(n) {
    kind=quesail::WorkspaceTabKind::TableData;profileId=p.id;database=n.database;page.request.node=n;pending.node=n;setObjectName("tableDataPane");
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);
    auto* toolbar = new quesail::ui::OverflowStrip;
    toolbar->setObjectName("dataToolbar");
    auto* tools = toolbar->row();
    QList<QToolButton*> toolbarButtons;
    auto button = [&](const char* text, const char* name, quesail::ui::QuickActionIcon icon) {
        auto* tool = new quesail::ui::Button(text, name, icon);
        tools->addWidget(tool);
        toolbarButtons << tool;
        return tool;
    };
    using Icon = quesail::ui::QuickActionIcon;
    refresh = button("刷新", "refreshData", Icon::Refresh);
    autoRefreshButton_ = button("自动刷新", "dataAutoRefresh", Icon::Events);
    autoRefreshButton_->setToolTip("仅刷新已打开且没有待提交修改的数据页。");
    auto* intervals = quesail::ui::attachToolbarMenu(autoRefreshButton_);
    auto* intervalGroup = new QActionGroup(intervals);
    intervalGroup->setExclusive(true);
    for (int seconds : {0, 5, 15, 30, 60}) {
        auto* action = intervals->addAction(seconds ? QString("每 %1 秒刷新").arg(seconds) : QString("关闭自动刷新"));
        action->setData(seconds);
        action->setCheckable(true);
        intervalGroup->addAction(action);
        if (seconds == 0)
            autoRefreshOff_ = action;
        connect(action, &QAction::triggered, this, [this, seconds] { setAutoRefreshInterval(seconds); });
    }
    autoRefreshOff_->setChecked(true);
    autoRefresh_ = new QTimer(this);
    autoRefresh_->setObjectName("tableDataRefreshTimer");
    connect(autoRefresh_, &QTimer::timeout, this, &DataPane::refreshAutomatically);
    add=button("新增记录","insertDataRow", Icon::Add);remove=button("删除所选行","deleteDataRow", Icon::Remove);commit=button("提交修改","commitData",Icon::Check);quesail::ui::setButtonIcon(commit,Icon::Check,Qt::white);commit->setProperty("primary",true);discard=button("放弃修改","discardData", Icon::Undo);auto* cell=button("查看单元格","viewDataCell", Icon::Views);stop=button("停止","stopData", Icon::Stop);
    tools->addStretch();
    using NodeAction = quesail::NodeAction;
    using TableAction = quesail::TableAction;
    const auto actions = quesail::nodeActions(node, true, p.driver);
    if (quesail::isGenericJdbc(p.driver) && node.kind=="table" && !p.readOnly && !p.http.enabled) {
        genericTableStructure_ = button("表结构", "dataEditTableStructure", Icon::EditTable);
        genericTableStructure_->setProperty("overflowExcluded",true);
        genericTableStructure_->hide();
        connect(genericTableStructure_, &QToolButton::clicked, this, &DataPane::tableDesignRequested);
    } else if (!quesail::isGenericJdbc(p.driver) && actions.contains(NodeAction::AlterTable)) {
        auto* design = button("表结构", "dataEditTableStructure", Icon::EditTable);
        connect(design, &QToolButton::clicked, this, &DataPane::tableDesignRequested);
        objectButtons_ << design;
    } else if (quesail::isCqlFamily(p.driver) && node.kind == "table" &&
               !p.readOnly && !p.http.enabled && !quesail::isSystemKeyspace(node.schema)) {
        cqlTableStructure_ = button("表结构", "dataEditTableStructure", Icon::EditTable);
        auto* menu = quesail::ui::attachToolbarMenu(cqlTableStructure_);
        using CqlAction = quesail::CqlTableAction;
        const struct { CqlAction action; const char* label; Icon icon; } commands[] = {
            {CqlAction::EditOptions, "编辑表属性", Icon::Settings},
            {CqlAction::AddColumn, "添加字段", Icon::Add},
            {CqlAction::DropColumn, "删除字段", Icon::Remove},
            {CqlAction::RenameKeyColumn, "重命名主键字段", Icon::EditTable},
        };
        for (const auto& [action,label,icon] : commands) {
            quesail::ui::addIconAction(*menu, icon, label, this, [this, action = action] {
                const auto& table = page.schema.node;
                if (loaded && !dirty() && !busy_ && !blocked &&
                    quesail::supportsCqlTableAction(driver_,table,action))
                    emit cqlTableEditRequested(table, action);
            });
        }
    }
    if (actions.contains(NodeAction::ObjectProperties)) {
        auto* properties = button(node.kind == "view" ? "视图属性" : "表属性", "dataShowTableProperties", Icon::Info);
        connect(properties, &QToolButton::clicked, this, &DataPane::tablePropertiesRequested);
        objectButtons_ << properties;
    }
    const struct { NodeAction available; TableAction task; Icon icon; } dataTools[] = {
        {NodeAction::ImportTable, TableAction::ImportCsv, Icon::Import},
        {NodeAction::ExportTable, TableAction::ExportCsv, Icon::Export},
        {NodeAction::Dictionary, TableAction::Dictionary, Icon::Document},
        {NodeAction::GenerateTableData, TableAction::GenerateData, Icon::Automation}
    };
    QMenu* dataMenu = nullptr;
    QToolButton* resultTools = nullptr;
    const bool toolsInResult = quesail::isGenericJdbc(driver_) || quesail::isH2Family(driver_) || driver_==quesail::DatabaseKind::HsqlDb || driver_==quesail::DatabaseKind::Derby || driver_==quesail::DatabaseKind::Ignite3 || driver_==quesail::DatabaseKind::Ignite2 || driver_==quesail::DatabaseKind::Dremio || quesail::isTrinoFamily(driver_) || quesail::hasAnalyticalJdbcWorkbench(driver_) || quesail::hasOlapWorkbench(driver_) || driver_==quesail::DatabaseKind::SQLite || driver_==quesail::DatabaseKind::Kylin || driver_==quesail::DatabaseKind::SunDb || driver_==quesail::DatabaseKind::Oscar || driver_==quesail::DatabaseKind::XuguDb || driver_==quesail::DatabaseKind::Redshift ||
        driver_==quesail::DatabaseKind::Tdengine || driver_==quesail::DatabaseKind::IoTDb || driver_==quesail::DatabaseKind::CnosDb || driver_==quesail::DatabaseKind::Db2 || driver_==quesail::DatabaseKind::Access || driver_==quesail::DatabaseKind::ManticoreSearch ||
        driver_==quesail::DatabaseKind::ClickHouse || driver_==quesail::DatabaseKind::DuckDb || driver_==quesail::DatabaseKind::Databend ||
        quesail::isCqlFamily(driver_) || usesTranswarpWarehouse(driver_) ||
        quesail::isMySqlFamily(driver_) || driver_ == quesail::DatabaseKind::SQLServer ||
        quesail::usesTypedPgwireValues(driver_);
    for (const auto& [available, task, icon] : dataTools) {
        const auto writes = quesail::tableActionWrites(task);
        if (!actions.contains(available) || !quesail::supportsTableAction(p.driver, task) ||
            (writes && (p.readOnly || p.http.enabled)))
            continue;
        if (!dataMenu) {
            auto* toolsButton = toolsInResult
                ? new quesail::ui::Button("数据工具", "dataTableTools", Icon::Settings, this)
                : button("数据工具", "dataTableTools", Icon::Settings);
            if (toolsInResult) resultTools = toolsButton;
            dataMenu = quesail::ui::attachToolbarMenu(toolsButton);
            objectButtons_ << toolsButton;
        }
        const auto text = task == TableAction::ExportCsv ? QString("导出整表") : quesail::tableActionName(task);
        auto* item = quesail::ui::addIconAction(*dataMenu, icon, text, this,
                                               [this, task = task] { emit tableTaskRequested(task); });
        if (writes)
            writeTools_ << item;
    }
    if (driver_==quesail::DatabaseKind::Kylin ||
        (quesail::isCqlFamily(driver_) && (node.kind != "table" || p.readOnly || p.http.enabled ||
            node.tableProperties.value("scyllaCdcLog").toBool()))) {
        for (auto* write : {add, remove, commit, discard}) {
            write->hide();
            toolbarButtons.removeAll(write);
        }
    }
    toolbar->complete(std::move(toolbarButtons));
    layout->addWidget(toolbar);
    auto* filter=new QWidget;filter->setObjectName("dataFilterToolbar");auto* controls=new QHBoxLayout(filter);quesail::ui::compactToolbarRow(controls,3,3);
    filterColumn=new quesail::ui::Select;filterColumn->setObjectName("dataFilterColumn");filterColumn->addItem("筛选字段",-1);controls->addWidget(filterColumn);
    filterOp=new quesail::ui::Select;filterOp->setObjectName("dataFilterOperator");
    filterOp->addItem("不筛选", int(Filter::None));
    for (const auto& [label, op] : filterOperations())
        filterOp->addItem(label, int(op));
    controls->addWidget(filterOp);
    filterValue=new quesail::ui::TextInput;filterValue->setObjectName("dataFilterValue");filterValue->setPlaceholderText("筛选值");controls->addWidget(filterValue,1);
    sortColumn=new quesail::ui::Select;sortColumn->setObjectName("dataSortColumn");sortColumn->addItem("按主键排序",-1);controls->addWidget(sortColumn);
    direction=new quesail::ui::Select;direction->setObjectName("dataSortDirection");direction->addItems({"升序","降序"});controls->addWidget(direction);
    apply=new quesail::ui::Button("应用","applyDataFilter", quesail::ui::QuickActionIcon::Filter);
    controls->addWidget(apply);
    advancedCriteria_ = new quesail::ui::Button("筛选与排序", "editDataCriteria", Icon::Settings);
    controls->addWidget(advancedCriteria_);
    if (quesail::isCqlFamily(driver_)) {
        for (QWidget* basic : QList<QWidget*>{filterColumn, filterOp, filterValue, sortColumn, direction, apply})
            basic->hide();
        advancedCriteria_->setText("分区筛选与排序");
        controls->addStretch();
    }
    connect(advancedCriteria_, &QToolButton::clicked, this, &DataPane::editDataCriteria);
    layout->addWidget(filter);
    grid=new quesail::ui::ObjectGrid;grid->setObjectName("dataGrid");model=new DataGridModel(grid);grid->setModel(model);grid->setItemDelegate(new CellDelegate(grid));grid->setAlternatingRowColors(true);grid->setSelectionMode(QAbstractItemView::ExtendedSelection);grid->setSelectionBehavior(QAbstractItemView::SelectItems);grid->setEditTriggers(QAbstractItemView::DoubleClicked|QAbstractItemView::EditKeyPressed);grid->verticalHeader()->setDefaultSectionSize(24);grid->horizontalHeader()->setDefaultSectionSize(170);grid->horizontalHeader()->setStretchLastSection(false);grid->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft|Qt::AlignVCenter);grid->setWordWrap(false);layout->addWidget(grid,1);
    quesail::ui::retainResultColumnVisibility(*grid);
    grid->horizontalHeader()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(grid->horizontalHeader(), &QWidget::customContextMenuRequested, this, &DataPane::showColumnSortMenu);
    auto* footer=new QWidget;auto* nav=new QHBoxLayout(footer);quesail::ui::compactToolbarRow(nav,3,3);
    first=new quesail::ui::Button("首页","firstDataPage", quesail::ui::QuickActionIcon::First);previous=new quesail::ui::Button("上一页","previousDataPage", quesail::ui::QuickActionIcon::Previous);next=new quesail::ui::Button("下一页","nextDataPage", quesail::ui::QuickActionIcon::Next);nav->addWidget(first);nav->addWidget(previous);nav->addWidget(next);
    pageSize=new quesail::ui::Select;pageSize->setObjectName("dataPageSize");
    const auto pageSizes = quesail::isCqlFamily(driver_) ? QList<int>{25,50,100,250,500,1000} : QList<int>{100,250,500,1000};
    for (int size : pageSizes) pageSize->addItem(QString::number(size) + " 行 / 页", size);
    pageSize->setCurrentIndex(pageSize->findData(page.request.pageSize));
    nav->addWidget(pageSize);summary=new QLabel("点击刷新加载数据");summary->setObjectName("dataSummary");summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);nav->addWidget(summary,1);auto* exportButton=new quesail::ui::Button("导出","exportDataCsv", quesail::ui::QuickActionIcon::Export);nav->addWidget(exportButton);layout->addWidget(footer);
    columns_ = new quesail::ui::Button("显示字段", "dataResultColumns", Icon::Columns);
    columnJump_ = new quesail::ui::Button("跳转列", "dataResultColumnJump", Icon::Locate);
    nav->insertWidget(nav->count() - 1, columns_);
    nav->insertWidget(nav->count() - 1, columnJump_);
    if (resultTools) nav->insertWidget(nav->count() - 1, resultTools);
    connect(columns_, &QToolButton::clicked, this, [this] { quesail::ui::editResultColumns(*grid); });
    connect(columnJump_, &QToolButton::clicked, this, [this] { quesail::ui::jumpToResultColumn(*grid); });
    transaction=new QLabel("修改暂存在当前页，点击提交后统一写入事务；失败时整批回滚。");transaction->setObjectName("dataTransactionStatus");transaction->setMargin(8);transaction->setWordWrap(true);layout->addWidget(transaction);
    connect(model,&DataGridModel::pendingChanged,this,[this]{updateActions();emit tabTitleChanged(tabTitle());});connect(grid->selectionModel(),&QItemSelectionModel::currentChanged,this,[this]{updateActions();});
    connect(grid->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { updateActions(); });
    connect(add,&QToolButton::clicked,this,[this]{model->addRow();auto index=model->index(model->rowCount()-1,0);grid->setCurrentIndex(index);grid->scrollTo(index);});
    connect(remove, &QToolButton::clicked, this, [this] { model->deleteRows(selectedRowsForDeletion()); });
    connect(commit, &QToolButton::clicked, this, &DataPane::commitChanges);
    connect(discard, &QToolButton::clicked, model, &DataGridModel::discard);
    connect(stop, &QToolButton::clicked, this, [this] {
        if (operation_ == Operation::Load)
            service_.cancelRead(requestId_);
        else if (operation_ == Operation::Commit)
            service_.cancelOperation();
    });
    connect(cell, &QToolButton::clicked, this, &DataPane::showCell);
    connect(exportButton, &QToolButton::clicked, this, &DataPane::exportData);
    connect(refresh,&QToolButton::clicked,this,&DataPane::requestRefresh);
    connect(apply,&QToolButton::clicked,this,[this]{if(confirmDiscard())queue(controlsRequest(),{});});connect(filterValue,&QLineEdit::returnPressed,apply,&QToolButton::click);
    connect(first,&QToolButton::clicked,this,[this]{auto request=page.request;request.offset=0;request.afterKey.clear();request.cqlCursor.clear();queue(request,{});});
    connect(previous,&QToolButton::clicked,this,[this]{if(history_.isEmpty())return;auto history=history_;auto request=history.takeLast();queue(request,history);});
    connect(next, &QToolButton::clicked, this, [this] {
        auto request = page.request;
        request.offset += page.result.rows.size();
        request.afterKey.clear();
        if (quesail::isCqlFamily(driver_)) {
            request.cqlCursor = page.nextCqlCursor;
        } else if (!page.result.rows.isEmpty() && !page.result.cellTruncated) {
            const auto &last = page.result.rows.constLast();
            for (int key : quesail::dataPageCursorColumns(page.schema, request)) {
                if (nullValue(last[key]) && page.schema.columns[key].primaryKey) {
                    request.afterKey.clear();
                    break;
                }
                request.afterKey << last[key];
            }
        }
        auto history = history_;
        history << page.request;
        queue(request, history);
    });
    connect(pageSize,QOverload<int>::of(&QComboBox::activated),this,[this]{if(confirmDiscard())queue(controlsRequest(),{});});
    connect(filterOp, qOverload<int>(&QComboBox::currentIndexChanged), this, &DataPane::updateActions);
    grid->setContextMenuPolicy(Qt::CustomContextMenu);connect(grid,&QWidget::customContextMenuRequested,this,[this](QPoint point){auto index=grid->indexAt(point);if(!index.isValid())return;grid->setCurrentIndex(index);quesail::ui::ContextMenu menu(this);quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Views, "查看单元格",this,&DataPane::showCell);quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Copy, "复制并包含列名",this,[this]{try{auto text=quesail::ui::resultSelectionText(grid,true,Qt::EditRole);if(!text.isNull())QApplication::clipboard()->setText(text);}catch(const std::exception& e){summary->setText(QString::fromUtf8(e.what()));}});appendDataEditActions(menu,*model,index,driver_);menu.execAt(grid->viewport()->mapToGlobal(point),grid);});
    auto* copy=new QShortcut(QKeySequence::Copy,grid);copy->setContext(Qt::WidgetWithChildrenShortcut);connect(copy,&QShortcut::activated,this,[this]{try{auto text=quesail::ui::resultSelectionText(grid,false,Qt::EditRole);if(!text.isNull())QApplication::clipboard()->setText(text);}catch(const std::exception& e){summary->setText(QString::fromUtf8(e.what()));}});
    connect(&service_, &quesail::QueryService::dataPageCompleted,
            this, &DataPane::finishPage);
    connect(&service_, &quesail::QueryService::dataCommitCompleted,
            this, &DataPane::finishCommit);
    setBusy(service_.operationBusy());
}

QVector<int> DataPane::selectedRowsForDeletion() const {
    return selectedDataRows(*grid);
}

void DataPane::updateActions() {
    const bool dirty = this->dirty();
    const bool writable = loaded && model->editable && !busy_ && !blocked;
    const bool canFilter = loaded && !busy_;
    const bool insertable = loaded && model->canInsertSingleRow && !busy_ && !blocked;
    const bool updatable = loaded && (model->canModifyCqlRow || model->canUpdateSingleRow) && !busy_ && !blocked;
    add->setEnabled((writable || insertable) && model->canAddRow());
    auto selected = writable || insertable || updatable ? selectedRowsForDeletion() : QVector<int>{};
    if (!writable && !model->canDeleteStagedRows(selected)) selected.clear();
    if (driver_==quesail::DatabaseKind::Tdengine && !quesail::tdengineCanDelete(model->schema) &&
        std::any_of(selected.cbegin(),selected.cend(),[this](int index) {
            return model->rows.value(index).state!=quesail::DataRowState::Inserted;
        })) selected.clear();
    const bool undoDelete = selected.size() == 1 && selected.first() >= 0 &&
        selected.first() < model->rows.size() &&
        model->rows[selected.first()].state == quesail::DataRowState::Deleted;
    const bool removeDraft = !writable && selected.size() == 1 &&
        model->rows[selected.first()].state == quesail::DataRowState::Inserted;
    remove->setEnabled(!selected.isEmpty());
    if (quesail::isCqlFamily(driver_))
        remove->setToolTip(QString("可删除同一分区内最多 %1 条记录。").arg(quesail::maxCqlDeleteRows));
    remove->setText(removeDraft ? QString("移除新增草稿") : undoDelete ? QString("撤销删除")
        : selected.size() > 1 ? QString("删除 %1 行").arg(selected.size()) : QString("删除所选行"));
    commit->setEnabled((writable || insertable || updatable) && dirty && !service_.busy());
    discard->setEnabled(!busy_ && dirty);
    refresh->setEnabled(!busy_);
    autoRefreshButton_->setEnabled(loaded || autoRefresh_->isActive());
    columns_->setEnabled(loaded && !busy_ && model->columnCount() > 0);
    columnJump_->setEnabled(columns_->isEnabled());
    for (auto* button : objectButtons_)
        button->setEnabled(!busy_ && !blocked);
    if (genericTableStructure_) {
        const bool supported=loaded && quesail::genericJdbcTableDesignDialect(page.schema.node)!=quesail::DatabaseKind::Unknown;
        if (genericTableStructure_->property("overflowExcluded").toBool()==supported) {
            genericTableStructure_->setProperty("overflowExcluded",!supported);
            if (!supported) genericTableStructure_->hide();
            genericTableStructure_->parentWidget()->layout()->invalidate();
        }
        genericTableStructure_->setEnabled(supported && !busy_ && !blocked && !dirty);
    }
    if (cqlTableStructure_) {
        cqlTableStructure_->setEnabled(loaded && !busy_ && !blocked && !dirty &&
            quesail::supportsCqlTableAction(driver_,page.schema.node,quesail::CqlTableAction::EditOptions));
    }
    for (auto* action : writeTools_)
        action->setEnabled(loaded && !dirty && !busy_ && !blocked);
    stop->setEnabled(operation_ != Operation::Idle);
    first->setEnabled(!busy_ && loaded && !dirty && (page.request.offset > 0 || !page.request.cqlCursor.isEmpty()));
    previous->setEnabled(!busy_ && !dirty && !history_.isEmpty());
    next->setEnabled(!busy_ && loaded && !dirty && page.hasMore && !page.result.truncated);
    const bool basicFilter = canFilter && page.request.filters.isEmpty() && page.request.filterExpression.isEmpty();
    const bool basicSort = canFilter && page.request.order.isEmpty();
    filterColumn->setEnabled(basicFilter);
    filterOp->setEnabled(basicFilter);
    const auto filterOperation = static_cast<Filter>(filterOp->currentData().toInt());
    filterValue->setEnabled(basicFilter && (filterOperation == Filter::None || filterNeedsValue(filterOperation)));
    sortColumn->setEnabled(basicSort);
    direction->setEnabled(basicSort);
    pageSize->setEnabled(canFilter);
    apply->setEnabled(basicFilter || basicSort);
    advancedCriteria_->setEnabled(!busy_ && !page.schema.columns.isEmpty());
    advancedCriteria_->setToolTip((page.request.filters.isEmpty() && page.request.order.isEmpty() &&
                                   page.request.filterExpression.isEmpty())
        ? QString("设置多条筛选条件和排序优先级") : QString("已应用高级条件。点击查看或修改。"));
    grid->setEnabled(!busy_);
    if (loaded)
        transaction->setText(blocked ? "提交结果待核对，请重新加载确认后再编辑"
                           : (driver_==quesail::DatabaseKind::QuestDb || quesail::isTrinoFamily(driver_)) && dirty
                               ? QString("%1 行待提交，记录尚未写入。").arg(model->pendingCount())
                           : (page.canInsertSingleRow || page.canModifyCqlRow) && dirty
                               ? QString("%1 行待提交。服务器会核对主键和原始记录。").arg(model->pendingCount())
                           : (driver_==quesail::DatabaseKind::Tdengine || driver_==quesail::DatabaseKind::IoTDb || driver_==quesail::DatabaseKind::CnosDb) ? page.readOnlyReason
                           : !page.editable ? page.readOnlyReason
                           : dirty ? QString("%1 行待提交；修改尚未写入数据库").arg(model->pendingCount())
                                   : "修改暂存在当前页，提交时使用独立事务；失败整批回滚。");
}

void DataPane::setBusy(bool busy) {
    busy_ = busy || operation_ != Operation::Idle;
    updateActions();
}

std::optional<quesail::ConnectionProfile> DataPane::targetProfile() {
    auto target = resolveProfile_();
    if (target) {
        *target = quesail::scopeDatabase(std::move(*target), node);
        exportContext_ = quesail::ui::exportContext(*target, node.database, node.schema);
        driver_ = target->driver;
    }
    return target;
}

bool DataPane::loadPage(bool automatic) {
    const auto profile = automatic ? autoRefreshProfile_ : targetProfile();
    const auto id = QUuid::createUuid().toString(QUuid::Id128);
    if (!profile)
        return false;
    if (!service_.dataPage(*profile, pending, id)) {
        if (!automatic)
            emit statusChanged("数据读取队列已满或正在执行其他数据库操作");
        return false;
    }
    automaticRead_ = automatic;
    startOperation(Operation::Load, id, automatic ? QString("正在自动刷新表数据…") : QString("正在读取表数据…"));
    return true;
}

void DataPane::setAutoRefreshInterval(int seconds) {
    if (seconds > 0) {
        if (!autoRefreshProfile_)
            autoRefreshProfile_ = targetProfile();
        if (autoRefreshProfile_) {
            autoRefresh_->start(seconds * 1000);
            autoRefreshButton_->setText(QString("每 %1 秒刷新").arg(seconds));
            return;
        }
    }
    autoRefresh_->stop();
    autoRefreshProfile_.reset();
    autoRefreshOff_->setChecked(true);
    autoRefreshButton_->setText("自动刷新");
}

void DataPane::stopAutomaticRefresh() {
    if (operation_ == Operation::Load && automaticRead_)
        cancelLoad();
    else
        setAutoRefreshInterval(0);
}

void DataPane::refreshAutomatically() {
    if (!autoRefresh_->isActive() || !loaded || busy_ || blocked || dirty() || !isVisible() ||
        grid->isEditingCell() || QApplication::activeModalWidget() || QApplication::activePopupWidget())
        return;
    const auto controls = controlsRequest();
    if (controls.filterColumn != page.request.filterColumn || controls.filter != page.request.filter ||
        controls.filterValue.toString() != page.request.filterValue.toString() ||
        controls.sortColumn != page.request.sortColumn || controls.descending != page.request.descending ||
        controls.pageSize != page.request.pageSize)
        return;
    pending = page.request;
    pending.refreshSchema = false;
    pendingHistory_ = history_;
    loadPage(true);
}

void DataPane::commitChanges() {
    if (service_.busy() || !dirty() || blocked)
        return;
    grid->setFocus();
    QApplication::sendPostedEvents();
    const auto profile = targetProfile();
    const auto id = QUuid::createUuid().toString(QUuid::Id128);
    if (profile && service_.commitData(*profile, model->schema, model->changes(), id))
        startOperation(Operation::Commit, id, quesail::isCqlFamily(driver_) ? "正在提交 CQL 记录…" :
            (driver_==quesail::DatabaseKind::Tdengine || driver_==quesail::DatabaseKind::IoTDb || driver_==quesail::DatabaseKind::CnosDb) ? "正在逐条提交记录…" : "正在事务中提交修改…");
}

void DataPane::startOperation(Operation operation, const QString &id, const QString &message) {
    operation_ = operation;
    requestId_ = id;
    setBusy(true);
    emit activityChanged();
    emit statusChanged(message);
}

void DataPane::finishOperation() {
    operation_ = Operation::Idle;
    requestId_.clear();
    setBusy(service_.operationBusy());
    emit activityChanged();
}

void DataPane::finishPage(const QString &id, const quesail::DataPageResult &result) {
    if (operation_ != Operation::Load || requestId_ != id)
        return;
    const bool automatic = std::exchange(automaticRead_, false);
    finishOperation();
    if (automatic) {
        if (result.cancelled || !result.error.isEmpty()) {
            setAutoRefreshInterval(0);
            summary->setText(result.cancelled ? "自动刷新已停止" : "自动刷新已停止，请手动刷新");
            emit statusChanged(summary->text());
        } else if (result.result.rows != page.result.rows || result.versions != page.versions ||
                   result.hasMore != page.hasMore || result.editable != page.editable ||
                   result.canInsertSingleRow != page.canInsertSingleRow ||
                   result.canUpdateSingleRow != page.canUpdateSingleRow ||
                   result.canModifyCqlRow != page.canModifyCqlRow ||
                   result.result.columns != page.result.columns ||
                   result.result.truncated != page.result.truncated ||
                   result.result.cellTruncated != page.result.cellTruncated) {
            emit statusChanged(applyPageResult(result));
        }
        emit operationFinished();
        return;
    }
    emit statusChanged(applyPageResult(result));
    if (!result.error.isEmpty() && !result.cancelled) {
        if (quesail::isCqlFamily(driver_)) transaction->setText(result.error);
        else emit errorOccurred("数据加载失败", result.error);
    }
    emit operationFinished();
}

void DataPane::finishCommit(const QString &id, const quesail::DataCommitResult &result) {
    if (operation_ != Operation::Commit || requestId_ != id)
        return;
    finishOperation();
    const auto detail = applyCommitResult(result);
    if (!result.error.isEmpty() || result.cancelled) {
        emit statusChanged(result.cancelled ? "数据提交已停止" : "数据提交失败");
        if (!result.cancelled && !quesail::isCqlFamily(driver_))
            emit errorOccurred("数据提交失败", detail);
    } else {
        emit statusChanged(detail);
        if (loadPage())
            return;
    }
    emit operationFinished();
}

void DataPane::finishCellEditing() {
    if (auto *focused = QApplication::focusWidget(); focused && grid->isAncestorOf(focused))
        grid->setFocus(Qt::OtherFocusReason);
}

void DataPane::cancelLoad() {
    if (operation_ != Operation::Load)
        return;
    service_.cancelRead(requestId_);
    if (std::exchange(automaticRead_, false))
        setAutoRefreshInterval(0);
    finishOperation();
}

QString DataPane::applyPageResult(const quesail::DataPageResult &result) {
    if (result.cancelled || !result.error.isEmpty()) {
        if (!loaded && !result.schema.columns.isEmpty()) {
            page.schema = result.schema;
            page.request = result.request;
            updateActions();
        }
        const auto status = result.cancelled ? QString("数据加载已停止") : QString("数据加载失败");
        summary->setText(status);
        return status;
    }
    acceptPage(result);
    return result.editable ? QString("数据已加载，可双击单元格编辑")
                           : "数据已加载 · " + result.readOnlyReason;
}

QString DataPane::applyCommitResult(const quesail::DataCommitResult &result) {
    if (result.cancelled || !result.error.isEmpty()) {
        blocked |= result.commitUnknown;
        if (result.commitUnknown && quesail::isCqlFamily(driver_)) {
            model->canInsertSingleRow = false;
            model->canModifyCqlRow = false;
            model->canUpdateSingleRow = false;
        }
        updateActions();
        auto detail = result.error;
        if (result.rolledBack)
            detail += "\n本批修改已全部回滚，当前页草稿仍保留。";
        if (result.commitUnknown)
            detail += "\n提交结果无法确认，请重新加载核对，避免重复提交。";
        transaction->setText(detail);
        return detail;
    }

    model->discard();
    blocked = true;
    updateActions();
    prepareFirstPage();
    return QString("已提交：新增 %1、修改 %2、删除 %3")
        .arg(result.inserted).arg(result.updated).arg(result.deleted);
}

void DataPane::preventEditingAfterSchemaChange() {
    blocked = true;
    model->editable = false;
    model->canInsertSingleRow = false;
    model->canModifyCqlRow = false;
    model->canUpdateSingleRow = false;
    updateActions();
    summary->setText("表结构已更新，请刷新数据后再编辑。");
}

void DataPane::preventEditingAfterConnectionChange() {
    stopAutomaticRefresh();
    blocked = true;
    model->editable = false;
    model->canInsertSingleRow = false;
    model->canModifyCqlRow = false;
    model->canUpdateSingleRow = false;
    updateActions();
    transaction->setText("连接配置已修改，请刷新数据后再编辑。");
}

bool DataPane::matchesTable(const QString &id, const quesail::CatalogNode &table,
                            bool wholeSchema) const {
    return profileId == id && node.database == table.database &&
           node.schema == table.schema &&
           (wholeSchema || node.object == table.object);
}

QString DataPane::tabTitle() const {
    return node.object + " · 数据" + (dirty() ? " *" : "");
}

QJsonObject DataPane::viewSettings() const {
    const auto& request = page.request;
    QJsonArray filters, order;
    for (const auto& rule : request.filters) {
        filters << QJsonObject{{"column", rule.column}, {"operator", int(rule.operation)},
                               {"value", QJsonValue::fromVariant(rule.value)}};
    }
    for (const auto& key : request.order)
        order << QJsonObject{{"column", key.column}, {"descending", key.descending}};
    return {{"filterColumn", request.filterColumn},
            {"filter", int(request.filter)},
            {"value", QJsonValue::fromVariant(request.filterValue)},
            {"sortColumn", request.sortColumn},
            {"descending", request.descending},
            {"filterTerms", filters},
            {"filterExpression", request.filterExpression},
            {"sortTerms", order},
            {"matchAny", request.matchAny},
            {"pageSize", request.pageSize}};
}

namespace {
void readViewSettings(quesail::DataPageRequest& request, const QJsonObject& view) {
    request.offset = 0;
    request.afterKey.clear();
    request.cqlCursor.clear();
    request.filterColumn = view["filterColumn"].toInt(-1);
    request.filter = static_cast<Filter>(view.value("filter").toInt(view["filterOp"].toInt()));
    request.filterValue = view.contains("value") ? view["value"].toVariant() : view["filterValue"].toVariant();
    request.sortColumn = view["sortColumn"].toInt(-1);
    request.descending = view["descending"].toBool();
    request.pageSize = qBound(1, view["pageSize"].toInt(100), 1000);
    request.matchAny = view["matchAny"].toBool();
    request.filterExpression = view["filterExpression"].toString();
    request.filters.clear();
    for (const auto& entry : view["filterTerms"].toArray()) {
        const auto term = entry.toObject();
        const auto column = term["column"].toString();
        if (column.isEmpty() || request.filters.size() >= quesail::maxDataFilterTerms) continue;
        request.filters << quesail::DataFilterTerm{column, static_cast<Filter>(term["operator"].toInt()),
                                                   term["value"].toVariant()};
    }
    request.order.clear();
    for (const auto& entry : view["sortTerms"].toArray()) {
        const auto term = entry.toObject();
        const auto column = term["column"].toString();
        if (column.isEmpty() || request.order.size() >= quesail::maxDataSortTerms) continue;
        request.order << quesail::DataSortTerm{column, term["descending"].toBool()};
    }
}
}

void DataPane::openSavedView(const QJsonObject& settings) {
    auto request = page.request;
    readViewSettings(request, settings);
    if (!busy_ && confirmDiscard())
        queue(request, {});
}

void DataPane::editDataCriteria() {
    if (busy_ || page.schema.columns.isEmpty())
        return;
    DataCriteriaDialog dialog(page.schema, controlsRequest(), driver_, this);
    if (dialog.exec() == QDialog::Accepted && confirmDiscard())
        queue(dialog.request(), {});
}

void DataPane::showColumnSortMenu(const QPoint& pos) {
    auto* header = grid->horizontalHeader();
    const int column = header->logicalIndexAt(pos);
    if (busy_ || column < 0 || column >= page.schema.columns.size())
        return;
    const auto name = page.schema.columns[column].name;
    if (quesail::isCqlFamily(driver_) && !quesail::cqlDataSortColumn(page.schema, name))
        return;
    quesail::ui::ContextMenu menu(this);
    using Icon = quesail::ui::QuickActionIcon;
    const auto order = selectedOrder(page.request, page.schema);
    auto applyOrder = [&](QVector<quesail::DataSortTerm> keys) {
        if (!confirmDiscard()) return;
        auto request = controlsRequest();
        request.order = std::move(keys);
        request.sortColumn = -1;
        request.descending = false;
        queue(request, {});
    };
    const auto addDirection = [&](bool descending) {
        const auto label = descending ? QString("降序") : QString("升序");
        const auto icon = descending ? Icon::Down : Icon::Up;
        quesail::ui::addIconAction(menu, icon, label + "排序", this, [&, descending] {
            applyOrder({{name, descending}});
        });
        if (!order.isEmpty() && order.size() < quesail::maxDataSortTerms &&
            std::none_of(order.cbegin(), order.cend(), [&](const auto& key) { return key.column == name; })) {
            quesail::ui::addIconAction(menu, icon, "追加" + label + "排序", this, [&, descending] {
                auto extended = order;
                extended << quesail::DataSortTerm{name, descending};
                applyOrder(std::move(extended));
            });
        }
    };
    addDirection(false);
    addDirection(true);
    if (!order.isEmpty()) {
        menu.addSeparator();
        quesail::ui::addIconAction(menu, Icon::Erase, "清除排序", this, [&] { applyOrder({}); });
    }
    menu.execAt(header->viewport()->mapToGlobal(pos), header);
}

void DataPane::updateSortIndicator() {
    const auto order = selectedOrder(page.request, page.schema);
    auto* header = grid->horizontalHeader();
    header->setSortIndicatorShown(!order.isEmpty());
    if (!order.isEmpty()) {
        for (int col = 0; col < page.schema.columns.size(); ++col) {
            if (page.schema.columns[col].name == order.first().column) {
                header->setSortIndicator(col, order.first().descending ? Qt::DescendingOrder : Qt::AscendingOrder);
                break;
            }
        }
    }
    QStringList terms;
    for (const auto& key : order)
        terms << key.column + (key.descending ? " 降序" : " 升序");
    header->setToolTip(terms.join("，"));
}

void DataPane::exportData() {
    const bool inceptor=usesTranswarpWarehouse(driver_);
    const bool hasAuthoritativeCache = quesail::isGenericJdbc(driver_) || driver_==quesail::DatabaseKind::CnosDb || driver_==quesail::DatabaseKind::IoTDb || driver_==quesail::DatabaseKind::Tdengine || driver_==quesail::DatabaseKind::ClickHouse || driver_==quesail::DatabaseKind::DuckDb || driver_==quesail::DatabaseKind::Databend || quesail::isMySqlFamily(driver_) || driver_ == quesail::DatabaseKind::SQLServer ||
        inceptor || driver_==quesail::DatabaseKind::Snowflake || driver_==quesail::DatabaseKind::DatabricksSql || driver_==quesail::DatabaseKind::Hive || quesail::usesSparkObjectDialect(driver_) || driver_==quesail::DatabaseKind::Impala || quesail::usesTypedPgwireValues(driver_);
    auto result = hasAuthoritativeCache ? page.result : cachedRows();
    if (hasAuthoritativeCache)
        result.truncated |= page.hasMore || page.request.offset > 0 || !history_.isEmpty();
    if (result.columns.isEmpty()) {
        emit statusChanged("请先加载数据再导出");
        return;
    }
    try {
        const auto path = quesail::ui::exportCachedResult(
            this, result, exportContext_, "表数据-" + node.object, driver_, node.object,
            driver_==quesail::DatabaseKind::IoTDb ? &page.schema :
            (quesail::isGenericJdbc(driver_) || inceptor || driver_==quesail::DatabaseKind::CnosDb || driver_==quesail::DatabaseKind::Tdengine || driver_ == quesail::DatabaseKind::ClickHouse || driver_ == quesail::DatabaseKind::DuckDb || driver_==quesail::DatabaseKind::Databend || driver_ == quesail::DatabaseKind::SQLServer || driver_==quesail::DatabaseKind::Snowflake || driver_==quesail::DatabaseKind::DatabricksSql || driver_==quesail::DatabaseKind::Hive || quesail::usesSparkObjectDialect(driver_) || driver_==quesail::DatabaseKind::Impala ||
             quesail::usesTypedPgwireValues(driver_)) && node.kind == "table" ? &page.schema : nullptr);
        if (!path.isEmpty())
            emit statusChanged("已提交导出任务：" + path);
    } catch (const std::exception &error) {
        emit errorOccurred("导出失败", QString::fromUtf8(error.what()));
    }
}

bool DataPane::confirmDiscard(){if(!dirty())return true;if(quesail::ui::MessageDialog::question(this,"未提交修改","丢弃当前页尚未提交的数据修改？",QMessageBox::Discard|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Discard)return false;model->discard();return true;}
quesail::DataPageRequest DataPane::controlsRequest() const {
    auto request = page.request;
    request.node = node;
    request.offset = 0;
    request.afterKey.clear();
    request.cqlCursor.clear();
    if (!loaded) return request;
    if (pageSize->currentIndex() >= 0)
        request.pageSize = pageSize->currentData().toInt();
    if (request.filters.isEmpty() && request.filterExpression.isEmpty()) {
        request.filterColumn = filterColumn->currentData().toInt();
        request.filter = static_cast<Filter>(filterOp->currentData().toInt());
        request.filterValue = filterValue->text();
    }
    if (request.order.isEmpty()) {
        request.sortColumn = sortColumn->currentData().toInt();
        request.descending = direction->currentIndex() == 1;
    }
    return request;
}
void DataPane::queue(const quesail::DataPageRequest &request,
                     QVector<quesail::DataPageRequest> history) {
    if (busy_)
        return;
    pending = request;
    pendingHistory_ = std::move(history);
    loadPage();
}

void DataPane::requestRefresh() {
    if (!busy_ && confirmDiscard()) {
        auto request = page.request;
        request.refreshSchema = true;
        if (quesail::isCqlFamily(driver_)) {
            request.offset = 0;
            request.cqlCursor.clear();
            queue(request, {});
            return;
        }
        queue(request, history_);
    }
}

void DataPane::prepareFirstPage(){auto request=page.request;request.offset=0;request.afterKey.clear();request.cqlCursor.clear();pending=request;pendingHistory_.clear();}
void DataPane::invalidateTable(const QString &replacementName) {
    if (!replacementName.isEmpty())
        node.name = node.object = replacementName;
    page.request.node=node;page.schema.node=node;model->schema.node=node;
    if(node.kind=="view" || node.kind=="materializedView") {
        page.request.filterColumn=page.request.sortColumn=-1;
        page.request.filter=quesail::DataFilter::None;page.request.filterValue.clear();page.request.descending=false;
        page.request.filters.clear();
        page.request.filterExpression.clear();
        page.request.order.clear();
        page.request.matchAny = false;
    }
    page.request.offset=0;page.request.afterKey.clear();page.request.cqlCursor.clear();pending=page.request;history_.clear();pendingHistory_.clear();
    blocked=true;loaded=false;model->editable=false;model->canInsertSingleRow=false;model->canModifyCqlRow=false;model->canUpdateSingleRow=false;updateActions();transaction->setText(node.kind=="view" || node.kind=="materializedView"?"视图已变化，请刷新后继续查询。":"表已变化，请刷新后继续编辑。");
    emit tabTitleChanged(tabTitle());
}
void DataPane::acceptPage(const quesail::DataPageResult& result) {
    const quesail::OperationTimer timing(quesail::TimedOperation::ApplyTableData);
    page = result;
    loaded = true;
    blocked = false;
    history_ = pendingHistory_;
    const QSignalBlocker filterBlock(filterColumn), sortBlock(sortColumn), operatorBlock(filterOp), sizeBlock(pageSize);
    filterColumn->clear();
    filterColumn->addItem("筛选字段", -1);
    sortColumn->clear();
    sortColumn->addItem("按主键排序", -1);
    for (int i = 0; i < result.schema.columns.size(); ++i) {
        const auto& name = result.schema.columns[i].name;
        filterColumn->addItem(name, i);
        sortColumn->addItem(name, i);
    }
    filterColumn->setCurrentIndex(filterColumn->findData(result.request.filterColumn));
    filterOp->setCurrentIndex(filterOp->findData(int(result.request.filter)));
    filterValue->setText(result.request.filterValue.toString());
    sortColumn->setCurrentIndex(sortColumn->findData(result.request.sortColumn));
    direction->setCurrentIndex(result.request.descending ? 1 : 0);
    pageSize->setCurrentIndex(pageSize->findData(result.request.pageSize));
    model->setPage(result);
    updateSortIndicator();
    summary->setText(QString("第 %1–%2 行%3")
        .arg(result.result.rows.isEmpty() ? 0 : result.request.offset + 1)
        .arg(result.request.offset + result.result.rows.size())
        .arg(result.hasMore ? "，还有更多" : ""));
    updateActions();
}
void DataPane::showCell(){auto index=grid->currentIndex();if(!index.isValid())return;auto value=model->rows[index.row()].values[index.column()];quesail::ui::Dialog dialog(this);dialog.setWindowTitle(model->schema.columns[index.column()].name);dialog.resize(760,530);QVBoxLayout layout(&dialog);QPlainTextEdit text; text.setReadOnly(true);QString content;if(nullValue(value))content="NULL";else if(value.userType()==QMetaType::QByteArray)content=QString::fromLatin1(value.toByteArray().toHex(' '));else{content=value.toString();QJsonParseError error;auto json=QJsonDocument::fromJson(content.toUtf8(),&error);if(error.error==QJsonParseError::NoError)content=QString::fromUtf8(json.toJson(QJsonDocument::Indented));}text.setPlainText(content);layout.addWidget(&text);quesail::ui::PushButton close("关闭");layout.addWidget(&close);connect(&close,&QPushButton::clicked,&dialog,&QDialog::accept);dialog.exec();}
QJsonObject DataPane::sessionState() const {
    auto state = viewSettings();
    state["kind"] = "data";
    state["profileId"] = profileId;
    state["database"] = database;
    state["schema"] = node.schema;
    state["object"] = node.object;
    state["nodeKind"] = node.kind;
    state["filterOp"] = state["filter"];
    state["filterValue"] = state["value"];
    return state;
}

void DataPane::restoreState(const QJsonObject& state) {
    readViewSettings(page.request, state);
    pending = page.request;
    summary->setText("点击刷新恢复此数据页");
}
