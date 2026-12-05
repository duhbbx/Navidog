#include "main_window.hpp"
#include "database_action_form.hpp"
#include "navigation_pane.hpp"
#include "navidog/cql_table_design.hpp"

#include <QDialogButtonBox>
#include <QHeaderView>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <QUuid>
#include <limits>

namespace {
namespace ui = navidog::ui;
namespace appearance = ui::databaseActionForm;
using Action = navidog::CqlTableAction;
using Role = navidog::CqlColumnRole;

class CqlTableDialog final : public ui::Dialog {
public:
    using ui::Dialog::Dialog;
    void reject() override { if (!saving) ui::Dialog::reject(); }
    bool saving = false;
};

void addRoles(ui::Select& select, bool keys) {
    select.addItem("普通字段", int(Role::Regular));
    select.addItem("静态字段", int(Role::Static));
    if (keys) {
        select.addItem("分区键", int(Role::PartitionKey));
        select.addItem("聚簇键 · 升序", int(Role::ClusteringAsc));
        select.addItem("聚簇键 · 降序", int(Role::ClusteringDesc));
    }
}

QStandardItem* roleItem(Role role) {
    const QString name = role == Role::PartitionKey ? "分区键" : role == Role::Static ? "静态字段"
        : role == Role::ClusteringAsc ? "聚簇键 · 升序" : role == Role::ClusteringDesc ? "聚簇键 · 降序" : "普通字段";
    auto* item = new QStandardItem(name);
    item->setData(int(role), Qt::UserRole);
    return item;
}

class RoleEditor final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem&, const QModelIndex&) const override {
        auto* select = new ui::Select(parent);
        addRoles(*select, true);
        return select;
    }
    void setEditorData(QWidget* editor, const QModelIndex& index) const override {
        auto* select = static_cast<ui::Select*>(editor);
        select->setCurrentIndex(select->findData(index.data(Qt::UserRole)));
    }
    void setModelData(QWidget* editor, QAbstractItemModel* model, const QModelIndex& index) const override {
        const auto* select = static_cast<ui::Select*>(editor);
        model->setItemData(index, {{Qt::EditRole, select->currentText()}, {Qt::UserRole, select->currentData()}});
    }
};
}

void MainWindow::cqlTableDialog(const QString& id, const navidog::CatalogNode& node, Action action) {
    if (service_.busy() || workspaceCloseFlow_) return;
    if (action != Action::Create && hasTableDataDraft(id, node)) {
        showError("表数据还有草稿", "请先提交或放弃此表的数据修改，再编辑表结构。");
        return;
    }
    const auto profile = databaseToolProfile(id, node);
    if (!profile || profile->readOnly || profile->http.enabled ||
        !navidog::supportsCqlTableAction(profile->driver, node, action)) return;
    const bool creating = action == Action::Create, editing = action == Action::EditOptions;
    const bool adding = action == Action::AddColumn, dropping = action == Action::DropColumn;
    const bool renaming = action == Action::RenameKeyColumn;
    const QString title = creating ? "新建表" : editing ? "编辑表属性" : adding ? "添加字段"
        : dropping ? "删除字段" : "重命名主键字段";

    CqlTableDialog dialog(this);
    dialog.setObjectName("cqlTableDialog");
    dialog.setProperty("databaseAction", true);
    dialog.setWindowTitle(title);
    dialog.resize(creating ? QSize(780, 720) : QSize(630, 465));
    auto* layout = appearance::layout(dialog, title,
        profile->name + " / " + node.schema + (creating ? QString{} : " / " + node.object));
    auto* form = ui::connectionForm::section(layout, creating || editing ? "表设置" : "字段设置", "sliders-horizontal");

    ui::TextInput *name = nullptr, *type = nullptr, *confirmation = nullptr;
    ui::Select *role = nullptr, *existing = nullptr;
    ui::NumberInput *ttl = nullptr, *grace = nullptr;
    ui::MultiLineInput* comment = nullptr;
    QStandardItemModel fields(0, 3, &dialog);
    fields.setHorizontalHeaderLabels({"字段名", "CQL 类型", "用途"});
    ui::ObjectGrid* grid = nullptr;
    if (creating || adding || renaming) {
        name = new ui::TextInput;
        name->setProperty("databaseActionInput", true);
        form->addRow(creating ? "表名" : renaming ? "新字段名" : "字段名", name);
    }
    if (creating) {
        grid = new ui::ObjectGrid;
        grid->setObjectName("cqlTableFields");
        grid->setModel(&fields);
        grid->setSelectionBehavior(QAbstractItemView::SelectRows);
        grid->setSelectionMode(QAbstractItemView::SingleSelection);
        grid->setAlternatingRowColors(true);
        grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        grid->setItemDelegateForColumn(2, new RoleEditor(grid));
        grid->setMinimumHeight(141);
        fields.appendRow({new QStandardItem("id"), new QStandardItem("uuid"), roleItem(Role::PartitionKey)});
        form->addRow(grid);

        auto* controls = new QWidget;
        auto* buttons = new QHBoxLayout(controls);
        buttons->setContentsMargins(0, 0, 0, 0);
        auto* addField = new ui::PushButton("添加");
        auto* removeField = new ui::PushButton("移除");
        auto* up = new ui::PushButton("上移");
        auto* down = new ui::PushButton("下移");
        addField->setIcon(ui::quickActionIcon(ui::QuickActionIcon::Add, false));
        removeField->setIcon(ui::quickActionIcon(ui::QuickActionIcon::Remove, false));
        up->setIcon(ui::quickActionIcon(ui::QuickActionIcon::Up, false));
        down->setIcon(ui::quickActionIcon(ui::QuickActionIcon::Down, false));
        for (auto* button : {addField, removeField, up, down}) {
            button->setAutoDefault(false);
            buttons->addWidget(button);
        }
        buttons->addStretch();
        form->addRow(controls);
        form->addRow(appearance::message("分区键和聚簇键采用表格中的顺序。双击可修改字段，类型可输入 map、tuple 或本键空间的自定义类型。"));
        const auto updateButtons = [&, addField, removeField, up, down] {
            const int row = grid->currentIndex().row();
            addField->setEnabled(fields.rowCount() < 300);
            removeField->setEnabled(row >= 0);
            up->setEnabled(row > 0);
            down->setEnabled(row >= 0 && row + 1 < fields.rowCount());
        };
        connect(grid->selectionModel(), &QItemSelectionModel::currentChanged, &dialog, updateButtons);
        connect(&fields, &QStandardItemModel::rowsInserted, &dialog, updateButtons);
        connect(&fields, &QStandardItemModel::rowsRemoved, &dialog, updateButtons);
        connect(addField, &QPushButton::clicked, &dialog, [&] {
            const auto index = fields.rowCount();
            fields.appendRow({new QStandardItem, new QStandardItem("text"), roleItem(Role::Regular)});
            grid->setCurrentIndex(fields.index(index, 0));
            grid->edit(fields.index(index, 0));
        });
        connect(removeField, &QPushButton::clicked, &dialog, [&] {
            const auto row = grid->currentIndex().row();
            if (row >= 0) fields.removeRow(row);
        });
        const auto move = [&](int offset) {
            const int index = grid->currentIndex().row();
            const int target = index + offset;
            if (index < 0 || target < 0 || target >= fields.rowCount()) return;
            auto items = fields.takeRow(index);
            fields.insertRow(target, items);
            grid->setCurrentIndex(fields.index(target, 0));
        };
        connect(up, &QPushButton::clicked, &dialog, [move] { move(-1); });
        connect(down, &QPushButton::clicked, &dialog, [move] { move(1); });
        updateButtons();
    }
    if (creating || editing) {
        ttl = new ui::NumberInput;
        ttl->setRange(0, 630720000);
        form->addRow("默认 TTL（秒）", ttl);
        grace = new ui::NumberInput;
        grace->setRange(0, std::numeric_limits<int>::max());
        grace->setValue(864000);
        form->addRow("墓碑保留期（秒）", grace);
        comment = new ui::MultiLineInput;
        comment->setMaximumHeight(60);
        form->addRow("注释", comment);
        if (editing) form->addRow(appearance::message("修改默认 TTL 将影响之后写入的数据。降低墓碑保留期前请确认集群修复周期。"));
    }
    if (adding) {
        type = new ui::TextInput;
        type->setText("text");
        type->setProperty("databaseActionInput", true);
        form->addRow("CQL 类型", type);
        role = new ui::Select;
        addRoles(*role, false);
        form->addRow("用途", role);
    }
    if (dropping || renaming) {
        existing = new ui::Select;
        form->insertRow(0, "选择字段", existing);
    }
    if (dropping) {
        confirmation = new ui::TextInput;
        confirmation->setObjectName("confirmNamespaceDrop");
        confirmation->setPlaceholderText("输入完整字段名");
        form->addRow("确认删除", confirmation);
        form->addRow(appearance::message("删除字段会移除其中的数据。", "databaseActionWarningText"));
    }
    auto* preview = appearance::sqlPreview(layout, profile->driver, "cqlTableSql");
    auto* feedback = appearance::message({});
    layout->addWidget(feedback);
    auto* buttons = new QDialogButtonBox(&dialog);
    auto* close = buttons->addButton("取消", QDialogButtonBox::RejectRole);
    auto* submit = buttons->addButton(creating ? "创建表" : dropping ? "删除字段" : adding ? "添加字段" : "保存修改",
                                      QDialogButtonBox::AcceptRole);
    submit->setObjectName(dropping ? "executeNamespaceDrop" : "executeNamespaceCreate");
    submit->setAutoDefault(false);
    layout->addWidget(buttons);
    connect(close, &QPushButton::clicked, &dialog, &QDialog::reject);

    navidog::CqlTableRequest request;
    request.action = action;
    bool ready = !editing && !existing, refresh = false;
    const auto readId = QUuid::createUuid().toString(QUuid::Id128);
    const auto writeId = QUuid::createUuid().toString(QUuid::Id128);
    const auto report = [&](const QString& text, bool error = false) {
        feedback->setText(text);
        feedback->setVisible(!text.isEmpty());
        feedback->setStyleSheet(error ? "color: #a22b2b;" : QString{});
    };
    const auto rebuild = [&] {
        submit->setEnabled(false);
        if (!ready || dialog.saving) return;
        if (name) request.name = name->text().trimmed();
        if (comment) request.options = navidog::CqlTableOptions{comment->toPlainText(), ttl->value(), grace->value()};
        if (creating) {
            request.columns.clear();
            for (int row = 0; row < fields.rowCount(); ++row) {
                request.columns << navidog::CqlColumnDraft{fields.item(row, 0)->text().trimmed(),
                    fields.item(row, 1)->text(), Role(fields.item(row, 2)->data(Qt::UserRole).toInt())};
            }
        }
        if (adding) request.columns = {{request.name, type->text(), Role(role->currentData().toInt())}};
        if (existing) request.selectedColumn = existing->currentData().value<navidog::CatalogNode>();
        if (confirmation) request.confirmation = confirmation->text();
        try {
            preview->setSourceSql(navidog::cqlTableSql(*profile, node, request));
            submit->setEnabled(!dropping || request.selectedColumn.name == request.confirmation);
        } catch (const std::exception& error) {
            preview->setSourceSql({});
            preview->setPlaceholderText(QString::fromUtf8(error.what()));
        }
    };
    if (name) connect(name, &QLineEdit::textChanged, &dialog, rebuild);
    if (comment) {
        connect(comment, &QPlainTextEdit::textChanged, &dialog, rebuild);
        connect(ttl, qOverload<int>(&QSpinBox::valueChanged), &dialog, rebuild);
        connect(grace, qOverload<int>(&QSpinBox::valueChanged), &dialog, rebuild);
    }
    if (grid) {
        connect(&fields, &QStandardItemModel::itemChanged, &dialog, rebuild);
        connect(&fields, &QStandardItemModel::rowsInserted, &dialog, rebuild);
        connect(&fields, &QStandardItemModel::rowsRemoved, &dialog, rebuild);
    }
    if (type) connect(type, &QLineEdit::textChanged, &dialog, rebuild);
    if (role) connect(role, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, rebuild);
    if (existing) connect(existing, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, rebuild);
    if (confirmation) connect(confirmation, &QLineEdit::textChanged, &dialog, rebuild);

    connect(&service_, &navidog::QueryService::objectDetailsCompleted, &dialog,
        [&](const QString& key, const navidog::CatalogObjectDetails& result) {
            if (key != readId || !editing) return;
            const auto oldTtl = result.settings.value("ttl", -1).toInt();
            const auto oldGrace = result.settings.value("gcGraceSeconds", -1).toInt();
            if (result.cancelled || !result.error.isEmpty() || oldTtl < 0 || oldGrace < 0) {
                report(result.error.isEmpty() ? QString("未能读取当前表属性。") : result.error, true);
                return;
            }
            request.previousOptions = navidog::CqlTableOptions{result.settings.value("comment").toString(), oldTtl, oldGrace};
            ttl->setValue(oldTtl);
            grace->setValue(oldGrace);
            comment->setPlainText(request.previousOptions->comment);
            form->parentWidget()->setEnabled(true);
            ready = true;
            report({});
            rebuild();
        });
    connect(&service_, &navidog::QueryService::catalogCompleted, &dialog,
        [&](const QString& key, const navidog::CatalogResult& result) {
            if (key != readId || !existing) return;
            if (result.cancelled || !result.error.isEmpty() || result.truncated) {
                report(result.error.isEmpty() ? QString("未能完整读取字段。") : result.error, true);
                return;
            }
            for (const auto& column : result.nodes) {
                const auto kind = column.tableProperties.value("cqlColumnKind").toString();
                const bool keyColumn = kind == "partition_key" || kind == "clustering";
                if (renaming ? keyColumn : kind == "regular" || kind == "static")
                    existing->addItem(column.name, QVariant::fromValue(column));
            }
            if (!existing->count()) {
                report(dropping ? "当前表没有可删除的普通或静态字段。" : "当前表没有可重命名的主键字段。");
                return;
            }
            form->parentWidget()->setEnabled(true);
            ready = true;
            report({});
            rebuild();
        });

    connect(submit, &QPushButton::clicked, &dialog, [&] {
        if (!submit->isEnabled()) return;
        if (!service_.changeCqlTable(*profile, node, request, writeId)) {
            report("请等待当前数据库操作完成。", true);
            return;
        }
        dialog.saving = true;
        form->parentWidget()->setEnabled(false);
        buttons->setEnabled(false);
        report("正在执行 CQL…");
        refreshWorkspaceActivity();
    });
    connect(&service_, &navidog::QueryService::objectChangeCompleted, &dialog,
        [&](const QString& key, const navidog::CatalogObjectChangeResult& result) {
            if (key != writeId) return;
            dialog.saving = false;
            refreshWorkspaceActivity();
            refresh |= result.applied || result.cancelled;
            if (result.applied) {
                status_->setText(creating ? "表已创建" : "表结构已保存");
                dialog.accept();
                return;
            }
            form->parentWidget()->setEnabled(true);
            buttons->setEnabled(true);
            report(result.error.isEmpty() ? QString("操作已停止。") : result.error, true);
            rebuild();
        });

    if (!ready) {
        form->parentWidget()->setEnabled(false);
        report(editing ? "正在读取表属性…" : "正在读取字段…");
        auto columns = node;
        columns.kind = "columns";
        if (editing ? !service_.objectDetails(*profile, node, readId)
                    : !service_.catalog(*profile, columns, readId, true))
            return;
    }
    rebuild();
    dialog.exec();
    if (refresh) navigation_->refreshFolder(id, node, creating || editing ? "tables" : "columns");
}
