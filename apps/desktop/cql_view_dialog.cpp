#include "main_window.hpp"
#include "database_action_form.hpp"
#include "navigation_pane.hpp"
#include "quesail/cql_views.hpp"

#include <QDialogButtonBox>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <QStandardItemModel>
#include <QUuid>
#include <algorithm>
#include <limits>

namespace {
namespace ui = quesail::ui;
namespace appearance = ui::databaseActionForm;

class CqlViewDialog final : public ui::Dialog {
public:
    using ui::Dialog::Dialog;
    void reject() override { if (!saving) ui::Dialog::reject(); }
    bool saving = false;
};

void initializeList(ui::ObjectList& list, QStandardItemModel& model, const QString& name) {
    list.setObjectName(name);
    list.setModel(&model);
    list.setEditTriggers(QAbstractItemView::NoEditTriggers);
    list.setMinimumHeight(130);
}
}

void MainWindow::cqlViewDialog(const QString& profileId, const quesail::CatalogNode& node, bool edit) {
    using quesail::CatalogNode;
    if (service_.busy() || workspaceCloseFlow_) return;
    const auto profile = databaseToolProfile(profileId, node);
    if (!profile || !quesail::isCqlFamily(profile->driver) || profile->readOnly || profile->http.enabled ||
        node.schema.isEmpty() || quesail::protectedSchema(profile->driver, node.schema) ||
        node.tableProperties.value("indexStorageView").toBool()) return;

    CqlViewDialog dialog(this);
    const QString title = edit ? "编辑物化视图属性" : "新建物化视图";
    dialog.setObjectName("cqlViewDialog");
    dialog.setProperty("databaseAction", true);
    dialog.setWindowTitle(title);
    dialog.resize(edit ? QSize(650, 460) : QSize(760, 675));
    auto* layout = appearance::layout(dialog, title,
        profile->name + " / " + node.schema + (edit ? " / " + node.object : QString{}), "database");
    auto* form = ui::connectionForm::section(layout, edit ? "视图属性" : "视图定义", "sliders-horizontal");
    auto* comment = new ui::MultiLineInput;
    comment->setMaximumHeight(65);
    comment->setObjectName("cqlViewComment");
    comment->setProperty("databaseActionInput", true);
    auto* grace = edit ? new ui::NumberInput : nullptr;
    ui::TextInput* name = nullptr;
    ui::Select* source = nullptr;
    ui::ObjectList* keyList = nullptr;
    ui::Select* extraKey = nullptr;
    ui::NumberInput* partitionCount = nullptr;
    ui::PushButton *addKey = nullptr, *removeKey = nullptr, *up = nullptr, *down = nullptr;
    QStandardItemModel projection(&dialog), keyModel(&dialog);
    if (edit) {
        grace->setObjectName("cqlViewGcGrace");
        grace->setRange(0, std::numeric_limits<int>::max());
        form->addRow("墓碑保留期（秒）", grace);
    } else {
        name = new ui::TextInput;
        name->setObjectName("cqlViewName");
        name->setProperty("databaseActionInput", true);
        form->addRow("物化视图名称", name);
        source = new ui::Select;
        source->setObjectName("cqlViewSource");
        form->addRow("源表", source);

        auto* lists = new QWidget;
        auto* split = new QHBoxLayout(lists);
        split->setContentsMargins(0, 0, 0, 0);
        auto* selectFields = new QVBoxLayout;
        auto* columnList = new ui::ObjectList;
        initializeList(*columnList, projection, "cqlViewProjection");
        selectFields->addWidget(appearance::message("输出字段"));
        selectFields->addWidget(columnList);
        split->addLayout(selectFields, 1);

        auto* keyFields = new QVBoxLayout;
        keyList = new ui::ObjectList;
        initializeList(*keyList, keyModel, "cqlViewKeyColumns");
        keyFields->addWidget(appearance::message("主键字段顺序"));
        keyFields->addWidget(keyList);
        split->addLayout(keyFields, 1);
        form->addRow(lists);

        auto* controls = new QWidget;
        auto* keyRow = new QHBoxLayout(controls);
        keyRow->setContentsMargins(0, 0, 0, 0);
        extraKey = new ui::Select;
        extraKey->setObjectName("cqlViewExtraKey");
        keyRow->addWidget(extraKey, 1);
        addKey = new ui::PushButton("添加");
        removeKey = new ui::PushButton("移除");
        up = new ui::PushButton("上移");
        down = new ui::PushButton("下移");
        for (auto* button : {addKey, removeKey, up, down}) {
            button->setAutoDefault(false);
            keyRow->addWidget(button);
        }
        form->addRow("可选主键字段", controls);
        partitionCount = new ui::NumberInput;
        partitionCount->setObjectName("cqlViewPartitionCount");
        partitionCount->setRange(1, 1);
        form->addRow("分区字段数量", partitionCount);
        form->addRow(appearance::message("主键列表中的前若干项作为分区字段，其余为聚簇字段。"));
    }
    form->addRow("注释", comment);

    auto* preview = appearance::sqlPreview(layout, profile->driver, "cqlViewPreview");
    auto* notice = appearance::message("");
    notice->setObjectName("cqlViewStatus");
    layout->addWidget(notice);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    auto* save = buttons->addButton(edit ? "保存修改" : "新建物化视图", QDialogButtonBox::AcceptRole);
    save->setObjectName("executeNamespaceCreate");
    save->setAutoDefault(false);
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    quesail::CqlViewRequest request;
    QStringList keys;
    QSet<QString> required;
    bool loading = true;
    bool updatingProjection = false;
    bool refresh = false;
    const auto rebuild = [&] {
        save->setEnabled(false);
        if (loading || dialog.saving || updatingProjection) return;
        request.comment = comment->toPlainText();
        if (edit) request.gcGraceSeconds = grace->value();
        else {
            request.name = name->text().trimmed();
            request.keyColumns = keys;
            request.partitionColumns = partitionCount->value();
            request.projection.clear();
            for (int i = 0; i < projection.rowCount(); ++i)
                if (projection.item(i)->checkState() == Qt::Checked) request.projection << projection.item(i)->text();
        }
        try {
            preview->setSourceSql(quesail::cqlViewSql(*profile, node, request));
            save->setEnabled(true);
        } catch (const std::exception& error) {
            preview->setSourceSql({});
            preview->setPlaceholderText(QString::fromUtf8(error.what()));
        }
    };
    connect(comment, &QPlainTextEdit::textChanged, &dialog, rebuild);
    if (edit) {
        grace->setEnabled(false);
        comment->setEnabled(false);
        connect(grace, qOverload<int>(&QSpinBox::valueChanged), &dialog, rebuild);
        const auto requestId = QUuid::createUuid().toString(QUuid::Id128);
        connect(&service_, &quesail::QueryService::objectDetailsCompleted, &dialog,
                [&, requestId](const QString& id, const quesail::CatalogObjectDetails& result) {
            if (id != requestId) return;
            const auto seconds = result.settings.value("gcGraceSeconds", -1).toInt();
            if (result.cancelled || !result.error.isEmpty() || seconds < 0) {
                notice->setText(result.error.isEmpty() ? "未能读取当前属性，请刷新目录后重试。" : result.error);
                return;
            }
            request.previous = quesail::CqlViewOptions{result.settings.value("comment").toString(), seconds};
            grace->setValue(seconds);
            comment->setPlainText(request.previous->comment);
            grace->setEnabled(true);
            comment->setEnabled(true);
            loading = false;
            notice->clear();
            rebuild();
        });
        notice->setText("正在读取当前属性…");
        if (!service_.objectDetails(*profile, node, requestId)) return;
    } else {
        connect(name, &QLineEdit::textChanged, &dialog, rebuild);
        connect(&projection, &QStandardItemModel::itemChanged, &dialog, rebuild);
    }

    QString catalogId;
    QString catalogKind;
    // Keep these handlers scoped to the modal dialog. The worker always
    // returns a request ID, including after cancellation.
    if (!edit) {
        const auto selectionChanged = [&, keyList, extraKey, addKey, removeKey, up, down] {
            const int position = keyList->currentIndex().row();
            addKey->setEnabled(!loading && extraKey->currentIndex() >= 0 && keys.size() == required.size());
            removeKey->setEnabled(!loading && position >= 0 && !required.contains(keys.value(position)));
            up->setEnabled(!loading && position > 0);
            down->setEnabled(!loading && position >= 0 && position + 1 < keys.size());
        };
        const auto renderKeys = [&, keyList, partitionCount, selectionChanged](int selected = 0) {
            const QSignalBlocker blockCount(partitionCount);
            partitionCount->setMaximum(qMax(1, int(keys.size())));
            keyModel.clear();
            for (int i = 0; i < keys.size(); ++i) {
                const auto role = i < partitionCount->value() ? QString("分区") : QString("聚簇");
                keyModel.appendRow(new QStandardItem(keys.at(i) + "  ·  " + role));
            }
            keyList->setCurrentIndex(keyModel.index(selected, 0));
            {
                const QScopedValueRollback<bool> guard(updatingProjection, true);
                for (int i = 0; i < projection.rowCount(); ++i) {
                    auto* field = projection.item(i);
                    const bool key = keys.contains(field->text());
                    if (key) field->setCheckState(Qt::Checked);
                    field->setCheckable(!key);
                }
            }
            selectionChanged();
            rebuild();
        };
        const auto requestCatalog = [&, source](CatalogNode parent, const QString& kind) {
            loading = true;
            preview->setSourceSql({});
            preview->setPlaceholderText("正在读取目录…");
            save->setEnabled(false);
            catalogId = QUuid::createUuid().toString(QUuid::Id128);
            parent.kind = kind;
            catalogKind = kind;
            source->setEnabled(false);
            notice->setText("正在读取目录…");
            if (!service_.catalog(*profile, parent, catalogId, true)) {
                source->setEnabled(true);
                notice->setText("请等待当前操作完成后重新选择源表。");
            }
        };
        connect(keyList->selectionModel(), &QItemSelectionModel::currentChanged, &dialog, selectionChanged);
        connect(extraKey, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, selectionChanged);
        connect(partitionCount, qOverload<int>(&QSpinBox::valueChanged), &dialog,
                [keyList, renderKeys] { renderKeys(keyList->currentIndex().row()); });
        connect(addKey, &QPushButton::clicked, &dialog, [&, extraKey, renderKeys] {
            const auto selected = extraKey->currentData().toString();
            if (selected.isEmpty() || keys.contains(selected) || keys.size() != required.size()) return;
            keys << selected;
            renderKeys(keys.size() - 1);
        });
        connect(removeKey, &QPushButton::clicked, &dialog, [&, keyList, renderKeys] {
            const int i = keyList->currentIndex().row();
            if (i < 0 || i >= keys.size() || required.contains(keys[i])) return;
            keys.removeAt(i);
            renderKeys(qMin(i, int(keys.size()) - 1));
        });
        const auto moveKey = [&, keyList, renderKeys](int offset) {
            const int from = keyList->currentIndex().row(), to = from + offset;
            if (from < 0 || to < 0 || from >= keys.size() || to >= keys.size()) return;
            keys.move(from, to);
            renderKeys(to);
        };
        connect(up, &QPushButton::clicked, &dialog, [moveKey] { moveKey(-1); });
        connect(down, &QPushButton::clicked, &dialog, [moveKey] { moveKey(1); });
        connect(source, qOverload<int>(&QComboBox::currentIndexChanged), &dialog,
                [&, source, renderKeys, requestCatalog] {
            request.source = source->currentData().value<CatalogNode>();
            loading = true;
            keys.clear();
            required.clear();
            projection.clear();
            renderKeys();
            save->setEnabled(false);
            if (request.source.kind == "table") requestCatalog(request.source, "columns");
        });
        connect(&service_, &quesail::QueryService::catalogCompleted, &dialog,
                [&, source, extraKey, partitionCount, renderKeys](const QString& id, const quesail::CatalogResult& result) {
            if (id != catalogId) return;
            source->setEnabled(node.kind != "table");
            if (result.cancelled || !result.error.isEmpty() || result.truncated) {
                notice->setText(result.error.isEmpty() ? "未能完整读取目录。" : result.error);
                return;
            }
            notice->clear();
            if (catalogKind == "tables") {
                const QSignalBlocker block(source);
                source->clear();
                source->addItem("选择源表");
                for (const auto& table : result.nodes)
                    if (!QUuid(table.key).isNull()) source->addItem(table.name, QVariant::fromValue(table));
                if (source->count() == 1) notice->setText("此键空间没有可用的源表。");
                return;
            }
            const QSignalBlocker blockExtra(extraKey), blockCount(partitionCount);
            request.sourceColumns = result.nodes;
            projection.clear();
            extraKey->clear();
            QVector<QPair<int, QString>> partition, clustering;
            for (const auto& column : result.nodes) {
                const auto role = column.tableProperties.value("cqlColumnKind").toString();
                const auto position = column.tableProperties.value("cqlColumnPosition").toInt();
                if (role == "partition_key") partition.push_back({position, column.name});
                else if (role == "clustering") clustering.push_back({position, column.name});
                else if (role == "regular") extraKey->addItem(column.name, column.name);
                else continue;
                auto* field = new QStandardItem(column.name);
                field->setToolTip(column.detail);
                field->setCheckable(true);
                field->setCheckState(Qt::Checked);
                projection.appendRow(field);
            }
            std::sort(partition.begin(), partition.end());
            std::sort(clustering.begin(), clustering.end());
            keys.clear();
            for (const auto& key : partition) keys << key.second;
            for (const auto& key : clustering) keys << key.second;
            required = QSet<QString>(keys.cbegin(), keys.cend());
            partitionCount->setMaximum(qMax(1, int(keys.size())));
            partitionCount->setValue(qMax(1, int(partition.size())));
            loading = false;
            renderKeys();
        });
        if (node.kind == "table") {
            const QSignalBlocker blockSource(source);
            request.source = node;
            source->addItem(node.object, QVariant::fromValue(node));
            requestCatalog(node, "columns");
        } else {
            requestCatalog(node, "tables");
        }
    }
    const auto saveId = QUuid::createUuid().toString(QUuid::Id128);
    connect(save, &QPushButton::clicked, &dialog, [&] {
        if (!service_.changeCqlView(*profile, node, request, saveId)) {
            notice->setText("请等待当前数据库操作完成。");
            return;
        }
        dialog.saving = true;
        form->parentWidget()->setEnabled(false);
        buttons->setEnabled(false);
        notice->setText("正在执行物化视图操作…");
        refreshWorkspaceActivity();
    });
    connect(&service_, &quesail::QueryService::objectChangeCompleted, &dialog,
            [&](const QString& id, const quesail::CatalogObjectChangeResult& result) {
        if (id != saveId) return;
        dialog.saving = false;
        refreshWorkspaceActivity();
        refresh = result.applied || result.cancelled;
        if (result.applied) {
            status_->setText(edit ? "物化视图属性已保存" : "物化视图已创建，数据库构建完成后可用于查询。");
            dialog.accept();
        } else {
            form->parentWidget()->setEnabled(true);
            buttons->setEnabled(true);
            notice->setText(result.cancelled ? "操作已停止，请刷新目录核对状态。" : result.error);
            rebuild();
        }
    });
    rebuild();
    dialog.exec();
    if (refresh) navigation_->refreshFolder(profileId, node, "views");
}
