#include "data_pane.hpp"
#include "components.hpp"
#include "navidog/node_actions.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/operation_timing.hpp"
#include "navidog/query_service.hpp"
#include "result_grid.hpp"
#include <QActionGroup>
#include <QTableView>
#include <QHeaderView>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QColor>
#include <QFont>
#include <QStyledItemDelegate>
#include <QMenu>
#include "message_dialog.hpp"
#include <QPlainTextEdit>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QShortcut>
#include <QClipboard>
#include <QApplication>
#include <QSignalBlocker>
#include <QSet>
#include <QUuid>
#include <algorithm>
#include <utility>
namespace {
bool nullValue(const QVariant& v){return !v.isValid() || v.isNull();}
bool sameValue(const QVariant& a,const QVariant& b){return nullValue(a)||nullValue(b)?nullValue(a)&&nullValue(b):a.userType()==b.userType() && a==b;}
bool binary(const navidog::TableColumn& column) {
    const auto type = column.type.section('(', 0, 0).trimmed().toUpper();
    const bool blob = type.contains("BLOB") && type != "BLOB SUB_TYPE 1" && type != "BLOB SUB_TYPE TEXT";
    return blob || type == "BYTEA" || type == "BINARY" || type == "VARBINARY" || type == "IMAGE" ||
        column.type.endsWith("FOR BIT DATA", Qt::CaseInsensitive);
}
class CellDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QWidget* createEditor(QWidget* parent,const QStyleOptionViewItem&,const QModelIndex&)const override{return new navidog::ui::TextInput(parent);}
    void setEditorData(QWidget* editor,const QModelIndex& index)const override{static_cast<QLineEdit*>(editor)->setText(index.data(Qt::EditRole).toString());}
    void setModelData(QWidget* editor,QAbstractItemModel* model,const QModelIndex& index)const override{model->setData(index,static_cast<QLineEdit*>(editor)->text());}
};
}
QVariant DataGridModel::data(const QModelIndex& i,int role)const {
    if(!i.isValid() || i.row()>=rows.size() || i.column()>=schema.columns.size())return {};const auto& row=rows[i.row()];const auto& value=row.values[i.column()];bool defaultValue=row.state==navidog::DataRowState::Inserted && !row.touched.contains(i.column());
    if(role==Qt::EditRole)return value.userType()==QMetaType::QByteArray?QString::fromLatin1(value.toByteArray().toHex()):value;
    if(role==Qt::DisplayRole || role==Qt::ToolTipRole) {
        if(defaultValue)return QString("DEFAULT");if(nullValue(value))return QString("NULL");if(value.userType()==QMetaType::QByteArray)return QString("[BLOB: %1 bytes]").arg(value.toByteArray().size());auto text=value.toString();auto max=role==Qt::ToolTipRole?1024:150;return text.size()>max?text.left(max)+"…":text;
    }
    if(role==Qt::BackgroundRole){if(row.state==navidog::DataRowState::Deleted)return QColor("#fbe8e6");if(row.state==navidog::DataRowState::Inserted)return QColor("#e7f4ec");if(row.touched.contains(i.column()))return QColor("#fff2ce");}
    if(role==Qt::FontRole && row.state==navidog::DataRowState::Deleted){QFont f;f.setStrikeOut(true);return f;}
    if(role==Qt::ForegroundRole && (defaultValue || nullValue(value)))return QColor("#8291a1");
    return {};
}
QVariant DataGridModel::headerData(int index,Qt::Orientation o,int role)const {
    if(o==Qt::Horizontal && role==Qt::UserRole)return index>=0 && index<schema.columns.size()?QVariant(schema.columns[index].name):QVariant{};
    if(role!=Qt::DisplayRole)return {};
    if(o==Qt::Horizontal){if(index<0 || index>=schema.columns.size())return {};auto c=schema.columns[index];return c.name+"\n"+c.type;}
    if(index<0 || index>=rows.size())return {};auto state=rows[index].state;return QString(state==navidog::DataRowState::Inserted?"+ ":state==navidog::DataRowState::Deleted?"− ":state==navidog::DataRowState::Modified?"● ":"")+QString::number(index+1);
}
Qt::ItemFlags DataGridModel::flags(const QModelIndex& i)const {
    auto f=QAbstractTableModel::flags(i);if(i.isValid() && editable && rows[i.row()].state!=navidog::DataRowState::Deleted && schema.columns[i.column()].protectedReason.isEmpty() && schema.columns[i.column()].generatedExpression.isEmpty())f|=Qt::ItemIsEditable;return f;
}
bool DataGridModel::setData(const QModelIndex& i,const QVariant& input,int role) {
    if(role!=Qt::EditRole || !(flags(i)&Qt::ItemIsEditable))return false;auto value=input;
    if(binary(schema.columns[i.column()]) && value.userType()==QMetaType::QString){auto hex=value.toString();hex.remove(' ');if(!QRegularExpression("^(?:[0-9a-fA-F]{2})*$").match(hex).hasMatch())return false;value=QByteArray::fromHex(hex.toLatin1());}
    if(value.userType()==QMetaType::QByteArray?value.toByteArray().size()>65536:value.toString().size()>32768)return false;
    auto& row=rows[i.row()];row.values[i.column()]=value;row.touched.insert(i.column());
    if(row.state!=navidog::DataRowState::Inserted){if(sameValue(value,row.original[i.column()]))row.touched.remove(i.column());row.state=row.touched.isEmpty()?navidog::DataRowState::Clean:navidog::DataRowState::Modified;}
    emit dataChanged(i,i);emit headerDataChanged(Qt::Vertical,i.row(),i.row());emit pendingChanged();return true;
}
void DataGridModel::setPage(const navidog::DataPageResult& page){beginResetModel();schema=page.schema;editable=page.editable;rows.clear();for(int i=0;i<page.result.rows.size();++i){navidog::DataRowChange row;row.original=row.values=page.result.rows[i];row.version=page.versions.value(i);rows<<row;}endResetModel();emit pendingChanged();}
void DataGridModel::addRow(){if(!editable || rows.size()>=1000)return;int index=rows.size();beginInsertRows({},index,index);navidog::DataRowChange row;row.state=navidog::DataRowState::Inserted;row.values.resize(schema.columns.size());rows<<row;endInsertRows();emit pendingChanged();}
void DataGridModel::deleteRows(QVector<int> selection) {
    if (!editable || selection.isEmpty())
        return;
    std::sort(selection.begin(), selection.end(), std::greater<int>{});
    selection.erase(std::unique(selection.begin(), selection.end()), selection.end());
    const bool toggle = selection.size() == 1;
    bool changed = false;
    for (int index : selection) {
        if (index < 0 || index >= rows.size())
            continue;
        auto& row = rows[index];
        using State = navidog::DataRowState;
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
void DataGridModel::restoreCell(const QModelIndex& i){if(!i.isValid() || i.row()>=rows.size())return;auto& row=rows[i.row()];if(row.state==navidog::DataRowState::Inserted){useDefault(i);return;}setData(i,row.original[i.column()]);}
void DataGridModel::useDefault(const QModelIndex& i){if(!i.isValid() || i.row()>=rows.size() || rows[i.row()].state!=navidog::DataRowState::Inserted)return;rows[i.row()].touched.remove(i.column());rows[i.row()].values[i.column()]={};emit dataChanged(i,i);emit pendingChanged();}
void DataGridModel::discard(){beginResetModel();for(int i=rows.size()-1;i>=0;--i){if(rows[i].state==navidog::DataRowState::Inserted)rows.removeAt(i);else{rows[i].values=rows[i].original;rows[i].state=navidog::DataRowState::Clean;rows[i].touched.clear();}}endResetModel();emit pendingChanged();}
int DataGridModel::pendingCount()const{int n=0;for(auto row:rows)if(row.state!=navidog::DataRowState::Clean)++n;return n;}
QVector<navidog::DataRowChange> DataGridModel::changes()const{QVector<navidog::DataRowChange> out;for(auto row:rows)if(row.state!=navidog::DataRowState::Clean)out<<row;return out;}
navidog::QueryResult DataGridModel::exportResult()const{navidog::QueryResult result;for(auto c:schema.columns){result.columns<<c.name;result.columnTypes<<c.type;}for(auto row:rows)if(row.state!=navidog::DataRowState::Deleted)result.rows<<row.values;return result;}
DataPane::DataPane(const navidog::ConnectionProfile &p, const navidog::CatalogNode &n,
                   navidog::QueryService &service, ResolveProfile resolveProfile,
                   QWidget *parent)
    : WorkspacePane(parent), service_(service), resolveProfile_(std::move(resolveProfile)),
      exportContext_(navidog::ui::exportContext(p, n.database, n.schema)),
      driver_(p.driver), node(n) {
    kind=navidog::WorkspaceTabKind::TableData;profileId=p.id;database=n.database;page.request.node=n;pending.node=n;setObjectName("tableDataPane");
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);
    auto* toolbar = new navidog::ui::OverflowStrip;
    toolbar->setObjectName("dataToolbar");
    auto* tools = toolbar->row();
    QList<QToolButton*> toolbarButtons;
    auto button = [&](const char* text, const char* name, navidog::ui::QuickActionIcon icon) {
        auto* tool = new navidog::ui::Button(text, name, icon);
        tools->addWidget(tool);
        toolbarButtons << tool;
        return tool;
    };
    using Icon = navidog::ui::QuickActionIcon;
    refresh = button("刷新", "refreshData", Icon::Refresh);
    autoRefreshButton_ = button("自动刷新", "dataAutoRefresh", Icon::Events);
    autoRefreshButton_->setToolTip("仅刷新已打开且没有待提交修改的数据页。");
    auto* intervals = navidog::ui::attachToolbarMenu(autoRefreshButton_);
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
    add=button("新增记录","insertDataRow", Icon::Add);remove=button("删除所选行","deleteDataRow", Icon::Remove);commit=button("提交修改","commitData",Icon::Check);navidog::ui::setButtonIcon(commit,Icon::Check,Qt::white);commit->setProperty("primary",true);discard=button("放弃修改","discardData", Icon::Undo);auto* cell=button("查看单元格","viewDataCell", Icon::Views);stop=button("停止","stopData", Icon::Stop);
    tools->addStretch();
    using NodeAction = navidog::NodeAction;
    using TableAction = navidog::TableAction;
    const auto actions = navidog::baseNodeActions(node.kind, true, p.driver);
    if (actions.contains(NodeAction::AlterTable)) {
        auto* design = button("表结构", "dataEditTableStructure", Icon::EditTable);
        connect(design, &QToolButton::clicked, this, &DataPane::tableDesignRequested);
        objectButtons_ << design;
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
    for (const auto& [available, task, icon] : dataTools) {
        const auto writes = navidog::tableActionWrites(task);
        if (!actions.contains(available) || !navidog::supportsTableAction(p.driver, task) ||
            (writes && (p.readOnly || p.http.enabled)))
            continue;
        if (!dataMenu) {
            auto* toolsButton = button("数据工具", "dataTableTools", Icon::Settings);
            dataMenu = navidog::ui::attachToolbarMenu(toolsButton);
            objectButtons_ << toolsButton;
        }
        const auto text = task == TableAction::ExportCsv ? QString("导出整表") : navidog::tableActionName(task);
        auto* item = navidog::ui::addIconAction(*dataMenu, icon, text, this,
                                               [this, task] { emit tableTaskRequested(task); });
        if (writes)
            writeTools_ << item;
    }
    toolbar->complete(std::move(toolbarButtons));
    layout->addWidget(toolbar);
    auto* filter=new QWidget;filter->setObjectName("dataFilterToolbar");auto* controls=new QHBoxLayout(filter);navidog::ui::compactToolbarRow(controls,3,3);
    filterColumn=new navidog::ui::Select;filterColumn->setObjectName("dataFilterColumn");filterColumn->addItem("筛选字段",-1);controls->addWidget(filterColumn);
    filterOp=new navidog::ui::Select;filterOp->setObjectName("dataFilterOperator");
    using F=navidog::DataFilter;for(auto x:QVector<QPair<QString,F>>{{"不筛选",F::None},{"等于",F::Equal},{"不等于",F::NotEqual},{"包含",F::Contains},{"小于",F::Less},{"大于",F::Greater},{"为 NULL",F::IsNull},{"非 NULL",F::IsNotNull}})filterOp->addItem(x.first,int(x.second));controls->addWidget(filterOp);
    filterValue=new navidog::ui::TextInput;filterValue->setObjectName("dataFilterValue");filterValue->setPlaceholderText("筛选值");controls->addWidget(filterValue,1);
    sortColumn=new navidog::ui::Select;sortColumn->setObjectName("dataSortColumn");sortColumn->addItem("按主键排序",-1);controls->addWidget(sortColumn);
    direction=new navidog::ui::Select;direction->setObjectName("dataSortDirection");direction->addItems({"升序","降序"});controls->addWidget(direction);
    apply=new navidog::ui::Button("应用","applyDataFilter", navidog::ui::QuickActionIcon::Filter);controls->addWidget(apply);layout->addWidget(filter);
    grid=new navidog::ui::ObjectGrid;grid->setObjectName("dataGrid");model=new DataGridModel(grid);grid->setModel(model);grid->setItemDelegate(new CellDelegate(grid));grid->setAlternatingRowColors(true);grid->setSelectionMode(QAbstractItemView::ExtendedSelection);grid->setSelectionBehavior(QAbstractItemView::SelectItems);grid->setEditTriggers(QAbstractItemView::DoubleClicked|QAbstractItemView::EditKeyPressed);grid->verticalHeader()->setDefaultSectionSize(24);grid->horizontalHeader()->setDefaultSectionSize(170);grid->horizontalHeader()->setStretchLastSection(false);grid->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft|Qt::AlignVCenter);grid->setWordWrap(false);layout->addWidget(grid,1);
    navidog::ui::retainResultColumnVisibility(*grid);
    auto* footer=new QWidget;auto* nav=new QHBoxLayout(footer);navidog::ui::compactToolbarRow(nav,3,3);
    first=new navidog::ui::Button("首页","firstDataPage", navidog::ui::QuickActionIcon::First);previous=new navidog::ui::Button("上一页","previousDataPage", navidog::ui::QuickActionIcon::Previous);next=new navidog::ui::Button("下一页","nextDataPage", navidog::ui::QuickActionIcon::Next);nav->addWidget(first);nav->addWidget(previous);nav->addWidget(next);
    pageSize=new navidog::ui::Select;pageSize->setObjectName("dataPageSize");for(int size:{100,250,500,1000})pageSize->addItem(QString::number(size)+" 行 / 页",size);nav->addWidget(pageSize);summary=new QLabel("点击刷新加载数据");summary->setObjectName("dataSummary");summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);nav->addWidget(summary,1);auto* exportButton=new navidog::ui::Button("导出","exportDataCsv", navidog::ui::QuickActionIcon::Export);nav->addWidget(exportButton);layout->addWidget(footer);
    columns_ = new navidog::ui::Button("显示字段", "dataResultColumns", Icon::Columns);
    columnJump_ = new navidog::ui::Button("跳转列", "dataResultColumnJump", Icon::Locate);
    nav->insertWidget(nav->count() - 1, columns_);
    nav->insertWidget(nav->count() - 1, columnJump_);
    connect(columns_, &QToolButton::clicked, this, [this] { navidog::ui::editResultColumns(*grid); });
    connect(columnJump_, &QToolButton::clicked, this, [this] { navidog::ui::jumpToResultColumn(*grid); });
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
    connect(first,&QToolButton::clicked,this,[this]{auto request=page.request;request.offset=0;request.afterKey.clear();queue(request,{});});
    connect(previous,&QToolButton::clicked,this,[this]{if(history_.isEmpty())return;auto history=history_;auto request=history.takeLast();queue(request,history);});
    connect(next, &QToolButton::clicked, this, [this] {
        auto request = page.request;
        request.offset += page.result.rows.size();
        request.afterKey.clear();
        if (!page.result.rows.isEmpty() && !page.result.cellTruncated) {
            const auto &last = page.result.rows.constLast();
            for (int key : navidog::dataPageCursorColumns(page.schema, request)) {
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
    connect(filterOp,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this]{auto op=navidog::DataFilter(filterOp->currentData().toInt());filterValue->setEnabled(op!=navidog::DataFilter::IsNull && op!=navidog::DataFilter::IsNotNull && !busy_);});
    grid->setContextMenuPolicy(Qt::CustomContextMenu);connect(grid,&QWidget::customContextMenuRequested,this,[this](QPoint point){auto index=grid->indexAt(point);if(!index.isValid())return;grid->setCurrentIndex(index);navidog::ui::ContextMenu menu(this);navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Views, "查看单元格",this,&DataPane::showCell);navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Copy, "复制并包含列名",this,[this]{try{auto text=navidog::ui::resultSelectionText(grid,true,Qt::EditRole);if(!text.isNull())QApplication::clipboard()->setText(text);}catch(const std::exception& e){summary->setText(QString::fromUtf8(e.what()));}});if(model->flags(index)&Qt::ItemIsEditable){navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Erase, "设为 NULL",this,[this,index]{model->setData(index,QVariant{});});navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Undo, "还原单元格",this,[this,index]{model->restoreCell(index);});if(model->rows[index.row()].state==navidog::DataRowState::Inserted)navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Check, "使用默认值",this,[this,index]{model->useDefault(index);});}menu.execAt(grid->viewport()->mapToGlobal(point),grid);});
    auto* copy=new QShortcut(QKeySequence::Copy,grid);copy->setContext(Qt::WidgetWithChildrenShortcut);connect(copy,&QShortcut::activated,this,[this]{try{auto text=navidog::ui::resultSelectionText(grid,false,Qt::EditRole);if(!text.isNull())QApplication::clipboard()->setText(text);}catch(const std::exception& e){summary->setText(QString::fromUtf8(e.what()));}});
    connect(&service_, &navidog::QueryService::dataPageCompleted,
            this, &DataPane::finishPage);
    connect(&service_, &navidog::QueryService::dataCommitCompleted,
            this, &DataPane::finishCommit);
    setBusy(service_.operationBusy());
}

QVector<int> DataPane::selectedRowsForDeletion() const {
    QSet<int> selected;
    for (const auto& range : grid->selectionModel()->selection())
        for (int row = range.top(); row <= range.bottom(); ++row)
            selected.insert(row);
    if (selected.isEmpty() && grid->currentIndex().isValid())
        selected.insert(grid->currentIndex().row());
    return QVector<int>(selected.cbegin(), selected.cend());
}

void DataPane::updateActions() {
    const bool dirty = this->dirty();
    const bool writable = loaded && model->editable && !busy_ && !blocked;
    const bool canFilter = loaded && !busy_;
    add->setEnabled(writable && model->rowCount() < 1000);
    const auto selected = writable ? selectedRowsForDeletion() : QVector<int>{};
    const bool undoDelete = selected.size() == 1 && selected.first() >= 0 &&
        selected.first() < model->rows.size() &&
        model->rows[selected.first()].state == navidog::DataRowState::Deleted;
    remove->setEnabled(!selected.isEmpty());
    remove->setText(undoDelete ? QString("撤销删除")
        : selected.size() > 1 ? QString("删除 %1 行").arg(selected.size()) : QString("删除所选行"));
    commit->setEnabled(writable && dirty && !service_.busy());
    discard->setEnabled(!busy_ && dirty);
    refresh->setEnabled(!busy_);
    autoRefreshButton_->setEnabled(loaded || autoRefresh_->isActive());
    columns_->setEnabled(loaded && !busy_ && model->columnCount() > 0);
    columnJump_->setEnabled(columns_->isEnabled());
    for (auto* button : objectButtons_)
        button->setEnabled(!busy_ && !blocked);
    for (auto* action : writeTools_)
        action->setEnabled(loaded && !dirty && !busy_ && !blocked);
    stop->setEnabled(operation_ != Operation::Idle);
    first->setEnabled(!busy_ && loaded && !dirty && page.request.offset > 0);
    previous->setEnabled(!busy_ && !dirty && !history_.isEmpty());
    next->setEnabled(!busy_ && loaded && !dirty && page.hasMore && !page.result.truncated);
    for (auto *control : QList<QWidget *>{apply, filterColumn, filterOp, filterValue,
                                          sortColumn, direction, pageSize})
        control->setEnabled(canFilter);
    grid->setEnabled(!busy_);
    if (loaded)
        transaction->setText(!page.editable ? page.readOnlyReason
                           : blocked ? "提交结果待核对，请重新加载确认后再编辑"
                           : dirty ? QString("%1 行待提交；修改尚未写入数据库").arg(model->pendingCount())
                                   : "修改暂存在当前页，提交时使用独立事务；失败整批回滚。");
}

void DataPane::setBusy(bool busy) {
    busy_ = busy || operation_ != Operation::Idle;
    updateActions();
}

std::optional<navidog::ConnectionProfile> DataPane::targetProfile() {
    auto target = resolveProfile_();
    if (target) {
        *target = navidog::scopeDatabase(std::move(*target), node);
        exportContext_ = navidog::ui::exportContext(*target, node.database, node.schema);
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
        startOperation(Operation::Commit, id, "正在事务中提交修改…");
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

void DataPane::finishPage(const QString &id, const navidog::DataPageResult &result) {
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
                   result.result.columns != page.result.columns ||
                   result.result.truncated != page.result.truncated ||
                   result.result.cellTruncated != page.result.cellTruncated) {
            emit statusChanged(applyPageResult(result));
        }
        emit operationFinished();
        return;
    }
    emit statusChanged(applyPageResult(result));
    if (!result.error.isEmpty() && !result.cancelled)
        emit errorOccurred("数据加载失败", result.error);
    emit operationFinished();
}

void DataPane::finishCommit(const QString &id, const navidog::DataCommitResult &result) {
    if (operation_ != Operation::Commit || requestId_ != id)
        return;
    finishOperation();
    const auto detail = applyCommitResult(result);
    if (!result.error.isEmpty() || result.cancelled) {
        emit statusChanged(result.cancelled ? "数据提交已停止" : "数据提交失败");
        if (!result.cancelled)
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

QString DataPane::applyPageResult(const navidog::DataPageResult &result) {
    if (result.cancelled || !result.error.isEmpty()) {
        const auto status = result.cancelled ? QString("数据加载已停止") : QString("数据加载失败");
        summary->setText(status);
        return status;
    }
    acceptPage(result);
    return result.editable ? QString("数据已加载，可双击单元格编辑")
                           : "数据已加载 · " + result.readOnlyReason;
}

QString DataPane::applyCommitResult(const navidog::DataCommitResult &result) {
    if (result.cancelled || !result.error.isEmpty()) {
        blocked |= result.commitUnknown;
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
    updateActions();
    summary->setText("表结构已更新，请刷新数据后再编辑。");
}

void DataPane::preventEditingAfterConnectionChange() {
    stopAutomaticRefresh();
    blocked = true;
    model->editable = false;
    updateActions();
    transaction->setText("连接配置已修改，请刷新数据后再编辑。");
}

bool DataPane::matchesTable(const QString &id, const navidog::CatalogNode &table,
                            bool wholeSchema) const {
    return profileId == id && node.database == table.database &&
           node.schema == table.schema &&
           (wholeSchema || node.object == table.object);
}

QString DataPane::tabTitle() const {
    return node.object + " · 数据" + (dirty() ? " *" : "");
}

QJsonObject DataPane::viewSettings() const {
    const auto &request = page.request;
    return {{"filterColumn", request.filterColumn},
            {"filter", int(request.filter)},
            {"value", QJsonValue::fromVariant(request.filterValue)},
            {"sortColumn", request.sortColumn},
            {"descending", request.descending},
            {"pageSize", request.pageSize}};
}

void DataPane::openSavedView(const QJsonObject &view) {
    auto request = page.request;
    request.offset = 0;
    request.afterKey.clear();
    request.filterColumn = view["filterColumn"].toInt(-1);
    request.filter = static_cast<navidog::DataFilter>(view["filter"].toInt());
    request.filterValue = view["value"].toVariant();
    request.sortColumn = view["sortColumn"].toInt(-1);
    request.descending = view["descending"].toBool();
    request.pageSize = qBound(10, view["pageSize"].toInt(100), 1000);
    if (!busy_ && confirmDiscard())
        queue(request, {});
}

void DataPane::exportData() {
    const auto result = cachedRows();
    if (result.columns.isEmpty()) {
        emit statusChanged("请先加载数据再导出");
        return;
    }
    try {
        const auto path = navidog::ui::exportCachedResult(
            this, result, exportContext_, "表数据-" + node.object, driver_, node.object);
        if (!path.isEmpty())
            emit statusChanged("已提交导出任务：" + path);
    } catch (const std::exception &error) {
        emit errorOccurred("导出失败", QString::fromUtf8(error.what()));
    }
}

bool DataPane::confirmDiscard(){if(!dirty())return true;if(navidog::ui::MessageDialog::question(this,"未提交修改","丢弃当前页尚未提交的数据修改？",QMessageBox::Discard|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Discard)return false;model->discard();return true;}
navidog::DataPageRequest DataPane::controlsRequest()const{auto request=page.request;request.node=node;request.pageSize=pageSize->currentData().toInt();request.offset=0;request.afterKey.clear();request.filterColumn=filterColumn->currentData().toInt();request.filter=navidog::DataFilter(filterOp->currentData().toInt());request.filterValue=filterValue->text();request.sortColumn=sortColumn->currentData().toInt();request.descending=direction->currentIndex()==1;return request;}
void DataPane::queue(const navidog::DataPageRequest &request,
                     QVector<navidog::DataPageRequest> history) {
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
        queue(request, history_);
    }
}

void DataPane::prepareFirstPage(){auto request=page.request;request.offset=0;request.afterKey.clear();pending=request;pendingHistory_.clear();}
void DataPane::invalidateTable(const QString &replacementName) {
    if (!replacementName.isEmpty())
        node.name = node.object = replacementName;
    page.request.node=node;page.schema.node=node;model->schema.node=node;
    if(node.kind=="view" || node.kind=="materializedView") {
        page.request.filterColumn=page.request.sortColumn=-1;
        page.request.filter=navidog::DataFilter::None;page.request.filterValue.clear();page.request.descending=false;
    }
    page.request.offset=0;page.request.afterKey.clear();pending=page.request;history_.clear();pendingHistory_.clear();
    blocked=true;loaded=false;model->editable=false;updateActions();transaction->setText(node.kind=="view" || node.kind=="materializedView"?"视图已变化，请刷新后继续查询。":"表已变化，请刷新后继续编辑。");
    emit tabTitleChanged(tabTitle());
}
void DataPane::acceptPage(const navidog::DataPageResult& result){
    const navidog::OperationTimer timing(navidog::TimedOperation::ApplyTableData);
    page=result;loaded=true;blocked=false;history_=pendingHistory_;QSignalBlocker filterBlock(filterColumn),sortBlock(sortColumn),opBlock(filterOp),sizeBlock(pageSize);filterColumn->clear();filterColumn->addItem("筛选字段",-1);sortColumn->clear();sortColumn->addItem("按主键排序",-1);for(int i=0;i<result.schema.columns.size();++i){auto c=result.schema.columns[i];filterColumn->addItem(c.name,i);sortColumn->addItem(c.name,i);}filterColumn->setCurrentIndex(filterColumn->findData(result.request.filterColumn));filterOp->setCurrentIndex(filterOp->findData(int(result.request.filter)));filterValue->setText(result.request.filterValue.toString());sortColumn->setCurrentIndex(sortColumn->findData(result.request.sortColumn));direction->setCurrentIndex(result.request.descending?1:0);pageSize->setCurrentIndex(pageSize->findData(result.request.pageSize));model->setPage(result);summary->setText(QString("第 %1–%2 行%3").arg(result.result.rows.isEmpty()?0:result.request.offset+1).arg(result.request.offset+result.result.rows.size()).arg(result.hasMore?"，还有更多":""));updateActions();}
void DataPane::showCell(){auto index=grid->currentIndex();if(!index.isValid())return;auto value=model->rows[index.row()].values[index.column()];navidog::ui::Dialog dialog(this);dialog.setWindowTitle(model->schema.columns[index.column()].name);dialog.resize(760,530);QVBoxLayout layout(&dialog);QPlainTextEdit text; text.setReadOnly(true);QString content;if(nullValue(value))content="NULL";else if(value.userType()==QMetaType::QByteArray)content=QString::fromLatin1(value.toByteArray().toHex(' '));else{content=value.toString();QJsonParseError error;auto json=QJsonDocument::fromJson(content.toUtf8(),&error);if(error.error==QJsonParseError::NoError)content=QString::fromUtf8(json.toJson(QJsonDocument::Indented));}text.setPlainText(content);layout.addWidget(&text);navidog::ui::PushButton close("关闭");layout.addWidget(&close);connect(&close,&QPushButton::clicked,&dialog,&QDialog::accept);dialog.exec();}
QJsonObject DataPane::sessionState()const{return {{"kind","data"},{"profileId",profileId},{"database",database},{"schema",node.schema},{"object",node.object},{"nodeKind",node.kind},{"pageSize",page.request.pageSize},{"filterColumn",page.request.filterColumn},{"filterOp",int(page.request.filter)},{"filterValue",page.request.filterValue.toString()},{"sortColumn",page.request.sortColumn},{"descending",page.request.descending}};}
void DataPane::restoreState(const QJsonObject& state){page.request.pageSize=state["pageSize"].toInt(100);page.request.filterColumn=state["filterColumn"].toInt(-1);page.request.filter=navidog::DataFilter(state["filterOp"].toInt());page.request.filterValue=state["filterValue"].toString();page.request.sortColumn=state["sortColumn"].toInt(-1);page.request.descending=state["descending"].toBool();pending=page.request;summary->setText("点击刷新恢复此数据页");}
