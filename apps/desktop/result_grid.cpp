#include "result_grid.hpp"
#include "components.hpp"
#include <QApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonDocument>
#include <QLabel>
#include <QPointer>
#include "message_dialog.hpp"
#include <QPlainTextEdit>
#include <QSet>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QTableView>
#include <QTabWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>
#include <stdexcept>
namespace quesail::ui {
namespace {
constexpr qint64 maxCopyCells=10000,maxCopyChars=2*1024*1024;
QString valueText(const QVariant& value){
    if(!value.isValid() || value.isNull())return "NULL";
    return value.userType()==QMetaType::QByteArray?QString::fromLatin1(value.toByteArray().toHex()):value.toString();
}
QString tsvField(QString value){
    if(value.contains('\t') || value.contains('\n') || value.contains('\r') || value.contains('"')){value.replace('"',"\"\"");return '"'+value+'"';}return value;
}

QStringList columnNames(const QAbstractItemModel& model) {
    QStringList names;
    names.reserve(model.columnCount());
    for (int column = 0; column < model.columnCount(); ++column)
        names << model.headerData(column, Qt::Horizontal, Qt::UserRole).toString();
    return names;
}

void chooseColumns(QTableView& grid, bool visibility) {
    QPointer<QAbstractItemModel> model = grid.model();
    if (!model || model->columnCount() == 0)
        return;
    const auto names = columnNames(*model);
    Dialog dialog(&grid);
    dialog.setObjectName(visibility ? "resultColumnVisibilityDialog" : "resultColumnJumpDialog");
    dialog.setWindowTitle(visibility ? "显示字段" : "跳转到列");
    dialog.resize(510, 420);
    auto* layout = new QVBoxLayout(&dialog);
    auto* search = new TextInput(&dialog);
    search->setObjectName("resultColumnSearch");
    search->setAccessibleName("搜索字段");
    search->setPlaceholderText("输入字段名称");
    search->setClearButtonEnabled(true);
    layout->addWidget(search);
    auto* list = new ObjectTree(&dialog);
    list->setObjectName("resultColumnList");
    list->setAccessibleName("字段列表");
    list->setColumnCount(2);
    list->setHeaderLabels({"字段", "列号"});
    list->setRootIsDecorated(false);
    list->setUniformRowHeights(true);
    list->header()->setStretchLastSection(false);
    list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    list->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    layout->addWidget(list, 1);
    auto* empty = new QLabel("没有匹配的字段", &dialog);
    empty->setObjectName("muted");
    empty->hide();
    layout->addWidget(empty);
    FormButtons* buttons = new FormButtons(&dialog);
    auto* confirm = buttons->button(QDialogButtonBox::Save);
    confirm->setText(visibility ? "应用" : "跳转");
    layout->addWidget(buttons);
    QVector<QTreeWidgetItem*> items;
    items.reserve(names.size());
    for (int visual = 0; visual < names.size(); ++visual) {
        const int column = grid.horizontalHeader()->logicalIndex(visual);
        if (column < 0)
            continue;
        auto* item = new QTreeWidgetItem(list, {names[column].isEmpty() ? "未命名字段" : names[column], QString::number(visual + 1)});
        item->setData(0, Qt::UserRole, column);
        if (visibility)
            item->setCheckState(0, grid.isColumnHidden(column) ? Qt::Unchecked : Qt::Checked);
        items << item;
    }
    const auto updateConfirm = [&] {
        confirm->setEnabled(visibility
            ? std::any_of(items.cbegin(), items.cend(), [](const auto* item) { return item->checkState(0) == Qt::Checked; })
            : list->currentItem() && !list->currentItem()->isHidden());
    };
    QObject::connect(list, &QTreeWidget::itemChanged, &dialog, updateConfirm);
    QObject::connect(list, &QTreeWidget::currentItemChanged, &dialog, updateConfirm);
    QObject::connect(search, &QLineEdit::textChanged, &dialog, [&](const QString& text) {
        QTreeWidgetItem* first = nullptr;
        for (auto* item : items) {
            item->setHidden(!item->text(0).contains(text.trimmed(), Qt::CaseInsensitive));
            if (!first && !item->isHidden())
                first = item;
        }
        if (!list->currentItem() || list->currentItem()->isHidden())
            list->setCurrentItem(first);
        empty->setVisible(!first);
        updateConfirm();
    });
    if (visibility) {
        auto* all = new PushButton("显示全部", &dialog);
        buttons->addButton(all, QDialogButtonBox::ActionRole);
        QObject::connect(all, &QPushButton::clicked, &dialog, [&] {
            const QSignalBlocker blocker(list);
            for (auto* item : items)
                item->setCheckState(0, Qt::Checked);
            updateConfirm();
        });
    } else {
        QObject::connect(list, &QTreeWidget::itemActivated, &dialog, [&] {
            if (confirm->isEnabled())
                dialog.accept();
        });
    }
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    list->setCurrentItem(items.value(0));
    search->setFocus();
    updateConfirm();
    if (dialog.exec() != QDialog::Accepted || !model || model != grid.model() ||
        names != columnNames(*model) || !confirm->isEnabled())
        return;
    if (visibility) {
        for (const auto* item : items)
            grid.setColumnHidden(item->data(0, Qt::UserRole).toInt(), item->checkState(0) != Qt::Checked);
        return;
    }
    const int column = list->currentItem()->data(0, Qt::UserRole).toInt();
    grid.setColumnHidden(column, false);
    const int row = grid.currentIndex().isValid() ? grid.currentIndex().row() : 0;
    const auto index = model->index(row, column);
    if (index.isValid()) {
        grid.setCurrentIndex(index);
        grid.scrollTo(index, QAbstractItemView::EnsureVisible);
    } else {
        auto* header = grid.horizontalHeader();
        const int visual = header->visualIndex(column);
        int sections = 0;
        for (int i = 0; i < visual; ++i)
            if (!header->isSectionHidden(header->logicalIndex(i)))
                ++sections;
        grid.horizontalScrollBar()->setValue(grid.horizontalScrollMode() == QAbstractItemView::ScrollPerPixel
            ? header->sectionPosition(column) : sections);
    }
    grid.setFocus();
}

void copySelection(QTableView* grid,bool headers){
    try{auto text=resultSelectionText(grid,headers);if(!text.isNull())QApplication::clipboard()->setText(text);}
    catch(const std::exception& e){quesail::ui::MessageDialog::information(grid,"选择范围过大",QString::fromUtf8(e.what()));}
}
void inspectCell(QTableView* grid,const QModelIndex& index){
    if(!index.isValid())return;
    const auto value=index.data(Qt::UserRole);const auto name=grid->model()->headerData(index.column(),Qt::Horizontal,Qt::UserRole).toString();
    Dialog dialog(grid);dialog.setObjectName("resultCellDialog");dialog.setWindowTitle(name+QString(" · 第 %1 行").arg(index.row()+1));dialog.resize(760,530);
    auto* layout=new QVBoxLayout(&dialog);auto* info=new QLabel;info->setTextFormat(Qt::PlainText);
    const bool binary=value.userType()==QMetaType::QByteArray,isNull=!value.isValid() || value.isNull();
    info->setText(isNull?"NULL":binary?QString("二进制 · %1 字节").arg(value.toByteArray().size()):QString("文本 · %1 字符").arg(value.toString().size()));layout->addWidget(info);
    auto* tabs=new QTabWidget;layout->addWidget(tabs,1);
    auto add=[&](QString title,QString text,QString object){auto* editor=new QPlainTextEdit;editor->setObjectName(object);editor->setReadOnly(true);editor->setLineWrapMode(QPlainTextEdit::NoWrap);editor->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));editor->setPlainText(text);tabs->addTab(editor,title);};
    add(binary?"十六进制":"文本",binary?QString::fromLatin1(value.toByteArray().toHex(' ')):valueText(value),"resultCellText");
    if(!isNull && !binary){QJsonParseError error;const auto json=QJsonDocument::fromJson(value.toString().toUtf8(),&error);if(error.error==QJsonParseError::NoError && !json.isNull())add("JSON",QString::fromUtf8(json.toJson(QJsonDocument::Indented)),"resultCellJson");}
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Close);auto* copy=buttons->addButton("复制原值",QDialogButtonBox::ActionRole);QObject::connect(copy,&QPushButton::clicked,&dialog,[value]{QApplication::clipboard()->setText(valueText(value));});QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);layout->addWidget(buttons);dialog.exec();
}
}

void retainResultColumnVisibility(QTableView& grid) {
    auto* model = grid.model();
    if (!model)
        return;
    struct Visibility {
        QStringList names;
        QSet<int> hidden;
    };
    const auto before = std::make_shared<Visibility>();
    QObject::connect(model, &QAbstractItemModel::modelAboutToBeReset, &grid, [&grid, model, before] {
        before->names = columnNames(*model);
        before->hidden.clear();
        for (int column = 0; column < model->columnCount(); ++column)
            if (grid.isColumnHidden(column))
                before->hidden.insert(column);
    });
    QObject::connect(model, &QAbstractItemModel::modelReset, &grid, [&grid, model, before] {
        const bool sameColumns = before->names == columnNames(*model);
        for (int column = 0; column < model->columnCount(); ++column)
            grid.setColumnHidden(column, sameColumns && before->hidden.contains(column));
    });
}

void editResultColumns(QTableView& grid) { chooseColumns(grid, true); }
void jumpToResultColumn(QTableView& grid) { chooseColumns(grid, false); }

QString resultSelectionText(QTableView* grid,bool includeHeaders,int valueRole){
    if(!grid || !grid->model() || !grid->selectionModel())return {};
    qint64 count=0;for(const auto& range:grid->selectionModel()->selection()){count+=qint64(range.height())*range.width();if(count>maxCopyCells)throw std::runtime_error("最多复制 10000 个单元格，请缩小选择范围或使用导出。");}
    auto indexes=grid->selectionModel()->selectedIndexes();if(indexes.isEmpty() && grid->currentIndex().isValid())indexes<<grid->currentIndex();
    indexes.erase(std::remove_if(indexes.begin(), indexes.end(), [grid](const auto& index) {
        return grid->isColumnHidden(index.column());
    }), indexes.end());
    if(indexes.isEmpty())return {};
    std::sort(indexes.begin(),indexes.end(),[](auto a,auto b){return a.row()==b.row()?a.column()<b.column():a.row()<b.row();});
    QSet<int> selectedColumns,selectedRows;for(auto index:indexes){selectedColumns.insert(index.column());selectedRows.insert(index.row());}
    if(qint64(selectedRows.size())*selectedColumns.size()>maxCopyCells)throw std::runtime_error("不连续选择展开后超过 10000 个单元格，请缩小选择范围或使用导出。");
    auto columns=selectedColumns.values();std::sort(columns.begin(),columns.end(),[grid](int a,int b){return grid->horizontalHeader()->visualIndex(a)<grid->horizontalHeader()->visualIndex(b);});QString text="";
    auto append=[&](const QString& value){if(text.size()+value.size()>maxCopyChars)throw std::runtime_error("复制内容超过 4 MiB，请缩小选择范围或使用导出。");text+=value;};
    if(includeHeaders){bool first=true;for(auto column:columns){if(!first)append("\t");append(tsvField(grid->model()->headerData(column,Qt::Horizontal,Qt::UserRole).toString()));first=false;}append("\n");}
    int position=0;bool firstRow=true;
    while(position<indexes.size()){
        if(!firstRow)append("\n");firstRow=false;const int row=indexes[position].row();bool firstColumn=true;QHash<int,QModelIndex> cells;
        while(position<indexes.size() && indexes[position].row()==row){cells.insert(indexes[position].column(),indexes[position]);++position;}
        for(auto column:columns){if(!firstColumn)append("\t");firstColumn=false;
            if(cells.contains(column))append(tsvField(valueText(cells[column].data(valueRole))));
        }
    }
    return text;
}
void configureResultGrid(ObjectGrid* grid, std::function<void(QMenu&, const QModelIndex&)> appendActions){
    retainResultColumnVisibility(*grid);
    grid->setAlternatingRowColors(true);grid->setSelectionBehavior(QAbstractItemView::SelectItems);grid->setSelectionMode(QAbstractItemView::ExtendedSelection);grid->setEditTriggers(QAbstractItemView::NoEditTriggers);grid->setWordWrap(false);
    grid->verticalHeader()->setDefaultSectionSize(24);grid->verticalHeader()->setMinimumWidth(38);auto* header=grid->horizontalHeader();header->setSectionResizeMode(QHeaderView::Interactive);header->setDefaultSectionSize(155);header->setStretchLastSection(false);header->setDefaultAlignment(Qt::AlignLeft|Qt::AlignVCenter);header->setSectionsMovable(true);
    auto* copy=new QShortcut(QKeySequence::Copy,grid);copy->setContext(Qt::WidgetWithChildrenShortcut);QObject::connect(copy,&QShortcut::activated,grid,[grid]{copySelection(grid,false);});
    auto* inspect=new QShortcut(QKeySequence(Qt::Key_F2),grid);inspect->setContext(Qt::WidgetWithChildrenShortcut);QObject::connect(inspect,&QShortcut::activated,grid,[grid]{inspectCell(grid,grid->currentIndex());});
    QObject::connect(grid,&QTableView::doubleClicked,grid,[grid](const QModelIndex& index) {
        if (grid->editTriggers().testFlag(QAbstractItemView::DoubleClicked) && (index.flags() & Qt::ItemIsEditable))
            return;
        grid->afterDoubleClick(index,[grid](const QModelIndex& activated) { inspectCell(grid,activated); });
    });
    grid->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(grid,&QWidget::customContextMenuRequested,grid,[grid,appendActions=std::move(appendActions)](QPoint point) {
        const auto index=grid->indexAt(point);
        ContextMenu menu(grid);
        using Icon = QuickActionIcon;
        if (index.isValid()) {
            if (!grid->selectionModel()->isSelected(index)) grid->setCurrentIndex(index);
            addIconAction(menu,Icon::Views,"查看单元格",grid,[grid,index] { inspectCell(grid,index); })
                ->setShortcut(QKeySequence(Qt::Key_F2));
            menu.addSeparator();
            addIconAction(menu,Icon::Copy,"复制",grid,[grid] { copySelection(grid,false); })->setShortcut(QKeySequence::Copy);
            addIconAction(menu,Icon::Copy,"复制并包含列名",grid,[grid] { copySelection(grid,true); });
            menu.addSeparator();
            addIconAction(menu,Icon::SelectAll,"全选",grid,&QTableView::selectAll);
        }
        if (appendActions) appendActions(menu,index);
        if (!menu.isEmpty()) menu.execAt(grid->viewport()->mapToGlobal(point),grid);
    });
}
}
