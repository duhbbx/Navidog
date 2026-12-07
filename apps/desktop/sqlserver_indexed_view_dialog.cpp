#include "main_window.hpp"
#include "database_action_form.hpp"
#include "navigation_pane.hpp"

#include <QDialogButtonBox>
#include <QStandardItemModel>
#include <QUuid>

namespace {
namespace ui = quesail::ui;
namespace appearance = ui::databaseActionForm;

class IndexedViewDialog final : public ui::Dialog {
public:
    using ui::Dialog::Dialog;
    void reject() override { if (!saving) ui::Dialog::reject(); }
    bool saving = false;
};
}

void MainWindow::sqlServerIndexedViewDialog(const QString& id, const quesail::CatalogNode& scope, bool existing) {
    using quesail::CatalogNode;
    if (service_.busy() || workspaceCloseFlow_) return;
    const auto profile = databaseToolProfile(id, scope);
    if (!profile || profile->readOnly || profile->http.enabled ||
        !quesail::supportsSqlServerIndexedViewTarget(profile->driver, scope)) return;

    IndexedViewDialog dialog(this);
    dialog.setObjectName("sqlServerIndexedViewDialog");
    dialog.setProperty("databaseAction", true);
    const QString title = existing ? "建立唯一聚集索引" : "新建索引视图";
    dialog.setWindowTitle(title);
    dialog.resize(755, existing ? 570 : 755);
    const auto context = profile->name + " / " + scope.schema + (existing ? " / " + scope.object : QString{});
    auto* layout = appearance::layout(dialog, title, context, "database");
    auto* form = ui::connectionForm::section(layout, "视图与索引", "sliders-horizontal");
    ui::TextInput* name = nullptr;
    SqlEditor* select = nullptr;
    if (!existing) {
        name = new ui::TextInput;
        name->setObjectName("sqlServerIndexedViewName");
        name->setProperty("databaseActionInput", true);
        form->addRow("视图名称", name);
        select = new SqlEditor;
        select->setDatabaseContext(*profile, profile->database, scope.schema);
        select->setObjectName("sqlServerIndexedViewSelect");
        select->setPlaceholderText("SELECT ... FROM schema.table");
        select->setMinimumHeight(108);
        select->setMaximumHeight(165);
        form->addRow("SELECT 查询", select);
    }
    auto* index = new ui::TextInput;
    index->setObjectName("sqlServerIndexedViewIndex");
    index->setProperty("databaseActionInput", true);
    if (existing) index->setText(("IX_" + scope.object).left(128));
    form->addRow("索引名称", index);

    auto* controls = new QWidget;
    auto* keyRow = new QHBoxLayout(controls);
    keyRow->setContentsMargins(0, 0, 0, 0);
    auto* columns = new ui::Select;
    columns->setObjectName("sqlServerIndexedViewColumn");
    auto* analyze = new ui::Button("读取字段", "sqlServerIndexedViewAnalyze", ui::QuickActionIcon::Refresh);
    auto* add = new ui::Button("添加", "sqlServerIndexedViewAddKey", ui::QuickActionIcon::Add);
    keyRow->addWidget(columns, 1);
    keyRow->addWidget(analyze);
    keyRow->addWidget(add);
    form->addRow("可用字段", controls);

    auto* keyPanel = new QWidget;
    auto* keyLayout = new QHBoxLayout(keyPanel);
    keyLayout->setContentsMargins(0, 0, 0, 0);
    auto* list = new ui::ObjectList;
    list->setObjectName("sqlServerIndexedViewKeys");
    list->setMinimumHeight(74);
    list->setMaximumHeight(105);
    list->setEditTriggers(QAbstractItemView::NoEditTriggers);
    auto* model = new QStandardItemModel(list);
    list->setModel(model);
    auto* actions = new QVBoxLayout;
    auto* up = new ui::Button("上移", "sqlServerIndexedViewMoveUp", ui::QuickActionIcon::Up);
    auto* down = new ui::Button("下移", "sqlServerIndexedViewMoveDown", ui::QuickActionIcon::Down);
    auto* remove = new ui::Button("移除", "sqlServerIndexedViewRemoveKey", ui::QuickActionIcon::Remove);
    for (auto* action : {up, down, remove}) actions->addWidget(action);
    actions->addStretch();
    keyLayout->addWidget(list, 1);
    keyLayout->addLayout(actions);
    form->addRow("索引键顺序", keyPanel);
    auto* hint = appearance::message("使用当前数据库中带 Schema 的表名。SQL Server 会在写入源表时同步维护索引。");
    layout->addWidget(hint);
    auto* preview = appearance::sqlPreview(layout, profile->driver, "sqlServerIndexedViewPreview");
    preview->setFormattingEnabled(false);
    auto* feedback = appearance::message({});
    feedback->setObjectName("sqlServerIndexedViewStatus");
    layout->addWidget(feedback);
    auto* buttons = new QDialogButtonBox(&dialog);
    auto* cancel = buttons->addButton("取消", QDialogButtonBox::RejectRole);
    auto* accept = buttons->addButton(title, QDialogButtonBox::AcceptRole);
    accept->setObjectName("executeNamespaceCreate");
    accept->setAutoDefault(false);
    layout->addWidget(buttons);

    CatalogNode node = scope;
    node.kind = "view";
    quesail::SqlServerIndexedViewState inspection;
    quesail::SqlServerIndexedViewDraft draft;
    QStringList keys;
    QString inspectedSelect;
    bool reading = false;
    const auto readId = QUuid::createUuid().toString(QUuid::Id128);
    const auto writeId = QUuid::createUuid().toString(QUuid::Id128);
    const auto feedbackText = [&](const QString& text, bool error = false) {
        feedback->setStyleSheet(error ? "QLabel { color: #a22b2b; }" : QString{});
        feedback->setText(text);
        feedback->setVisible(!text.isEmpty());
    };
    const auto refresh = [&] {
        const bool busy = reading || dialog.saving;
        const bool ready = !busy && !inspection.columns.isEmpty() &&
            (existing ? inspection.schemaBound && inspection.indexes.isEmpty() : select->toPlainText() == inspectedSelect);
        if (name) name->setEnabled(!busy);
        if (select) select->setEnabled(!busy);
        index->setEnabled(!busy);
        analyze->setEnabled(!busy && (existing || !select->toPlainText().trimmed().isEmpty()));
        columns->setEnabled(ready);
        const int row = list->currentIndex().row();
        up->setEnabled(ready && row > 0);
        down->setEnabled(ready && row >= 0 && row + 1 < keys.size());
        remove->setEnabled(ready && row >= 0);
        add->setEnabled(ready && columns->currentIndex() >= 0 && !keys.contains(columns->currentText()) && keys.size() < 16);
        cancel->setEnabled(!dialog.saving);
        accept->setEnabled(false);
        if (!ready) {
            if (!busy) preview->setSourceSql({});
            return;
        }
        if (name) node.name = node.object = name->text().trimmed();
        draft = {select ? select->toPlainText() : QString{}, index->text().trimmed(), keys, inspection.identity};
        try {
            auto statements = quesail::sqlServerIndexedViewStatements(*profile, node, draft);
            const auto indexSql = statements.takeLast();
            QString sql = statements.takeFirst() + ";\n" + statements.takeFirst() + ";\nGO\n";
            if (!statements.isEmpty()) sql += statements.first() + "\nGO\n";
            preview->setSourceSql(sql + indexSql);
            accept->setEnabled(true);
        } catch (const std::exception& error) {
            preview->setSourceSql({});
            preview->setPlaceholderText(QString::fromUtf8(error.what()));
        }
    };
    const auto renderKeys = [&](int selected) {
        model->clear();
        for (const auto& key : keys) model->appendRow(new QStandardItem(key));
        list->setCurrentIndex(model->index(selected, 0));
        refresh();
    };
    const auto read = [&] {
        const auto query = select ? select->toPlainText() : QString{};
        if (!service_.inspectIndexedView(*profile, scope, query, readId)) {
            feedbackText("存在正在执行的操作，请稍后读取。", true);
            return;
        }
        inspectedSelect = query;
        reading = true;
        refresh();
        feedbackText("正在读取视图查询字段…");
    };
    connect(analyze, &QToolButton::clicked, &dialog, read);
    if (select) connect(select, &QPlainTextEdit::textChanged, &dialog, [&] {
        inspection = {};
        keys.clear();
        columns->clear();
        renderKeys(-1);
        feedbackText({});
    });
    if (name) connect(name, &QLineEdit::textChanged, &dialog, refresh);
    connect(index, &QLineEdit::textChanged, &dialog, refresh);
    connect(columns, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, refresh);
    connect(list->selectionModel(), &QItemSelectionModel::selectionChanged, &dialog, refresh);
    connect(add, &QToolButton::clicked, &dialog, [&] {
        keys << columns->currentText();
        renderKeys(int(keys.size()) - 1);
    });
    connect(remove, &QToolButton::clicked, &dialog, [&] {
        const int row = list->currentIndex().row();
        if (row < 0 || row >= keys.size()) return;
        keys.removeAt(row);
        renderKeys(qMin(row, int(keys.size()) - 1));
    });
    const auto move = [&](int direction) {
        const int row = list->currentIndex().row(), next = row + direction;
        if (row < 0 || row >= keys.size() || next < 0 || next >= keys.size()) return;
        keys.move(row, next);
        renderKeys(next);
    };
    connect(up, &QToolButton::clicked, &dialog, [&] { move(-1); });
    connect(down, &QToolButton::clicked, &dialog, [&] { move(1); });
    connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(&service_, &quesail::QueryService::indexedViewInspectionCompleted, &dialog,
        [&](const QString& responseId, quesail::SqlServerIndexedViewState result) {
            if (responseId != readId) return;
            reading = false;
            inspection = std::move(result);
            for (auto it = keys.begin(); it != keys.end();) {
                if (inspection.columns.contains(*it)) ++it;
                else it = keys.erase(it);
            }
            columns->clear();
            columns->addItems(inspection.columns);
            if (!inspection.error.isEmpty()) feedbackText(inspection.error, true);
            else if (existing && (!inspection.schemaBound || !inspection.indexes.isEmpty()))
                feedbackText("请使用尚未建立索引的 SCHEMABINDING 视图。", true);
            else feedbackText({});
            renderKeys(0);
        });
    connect(accept, &QPushButton::clicked, &dialog, [&] {
        if (!accept->isEnabled()) return;
        if (!service_.createIndexedView(*profile, node, draft, writeId)) {
            feedbackText("存在正在执行的操作，请稍后保存。", true);
            return;
        }
        dialog.saving = true;
        refresh();
        feedbackText("正在建立唯一聚集索引…");
    });
    connect(&service_, &quesail::QueryService::objectChangeCompleted, &dialog,
        [&](const QString& responseId, const quesail::CatalogObjectChangeResult& result) {
            if (responseId != writeId) return;
            dialog.saving = false;
            if (result.applied) {
                dialog.accept();
                return;
            }
            refresh();
            feedbackText(result.error, true);
        });
    refresh();
    if (existing) read();
    if (dialog.exec() == QDialog::Accepted)
        navigation_->refreshFolder(id, node, "views");
}
