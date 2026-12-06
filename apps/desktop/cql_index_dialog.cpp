#include "main_window.hpp"
#include "database_action_form.hpp"
#include "navigation_pane.hpp"
#include "navidog/cql_indexes.hpp"
#include <QDialogButtonBox>
#include <QMap>
#include <QUuid>

void MainWindow::cqlIndexDialog(const QString& profileId, const navidog::CatalogNode& node, bool drop) {
    if (service_.busy()) return;
    const auto profile = databaseToolProfile(profileId, node);
    if (!profile || !navidog::isCqlFamily(profile->driver) || profile->readOnly || navidog::protectedSchema(profile->driver, node.schema))
        return;
    namespace ui = navidog::ui;
    namespace appearance = ui::databaseActionForm;
    class IndexDialog final : public ui::Dialog {
    public:
        using ui::Dialog::Dialog;
        bool saving = false;
        void reject() override { if (!saving) ui::Dialog::reject(); }
    } dialog(this);
    const QString title = drop ? "删除索引" : "新建索引";
    dialog.setObjectName("cqlIndexDialog");
    dialog.setProperty("databaseAction", true);
    dialog.setWindowTitle(title);
    dialog.resize(620, 385);
    auto* layout = appearance::layout(dialog, title, profile->name + " / " + node.schema + " / " + node.object, "key-round");
    auto* fields = ui::connectionForm::section(layout, drop ? "删除确认" : "索引设置", "sliders-horizontal");
    auto* form = fields->parentWidget();
    auto* name = new ui::TextInput(form);
    name->setProperty("databaseActionInput", true);
    name->setObjectName(drop ? "confirmNamespaceDrop" : "cqlIndexName");
    fields->addRow(drop ? "输入完整索引名称" : "索引名称", name);
    auto* column = drop ? nullptr : new ui::Select(form);
    if (column) {
        column->setObjectName("cqlIndexColumn");
        column->addItem("正在读取字段…");
        column->setEnabled(false);
        fields->addRow("索引字段", column);
    } else {
        name->setPlaceholderText(node.name);
    }
    using IndexKind = navidog::CqlIndexKind;
    auto* indexType = drop ? nullptr : new ui::Select(form);
    if (indexType) {
        indexType->setObjectName("cqlIndexType");
        const bool scylla = profile->driver == navidog::DatabaseKind::ScyllaDb;
        indexType->addItem(scylla ? "全局二级索引" : "二级索引", int(IndexKind::Secondary));
        if (scylla)
            indexType->addItem("本地二级索引", int(IndexKind::LocalSecondary));
        else
            indexType->addItem("存储附加索引（Cassandra 5.0+）", int(IndexKind::StorageAttached));
        fields->addRow("索引类型", indexType);
    }
    auto* preview = appearance::sqlPreview(layout, profile->driver, "cqlIndexPreview");
    auto* message = appearance::message({});
    message->setObjectName("cqlIndexStatus");
    layout->addWidget(message);
    auto* buttons = new QDialogButtonBox(&dialog);
    auto* cancel = buttons->addButton("取消", QDialogButtonBox::RejectRole);
    auto* apply = buttons->addButton(title, QDialogButtonBox::AcceptRole);
    apply->setObjectName(drop ? "executeNamespaceDrop" : "executeNamespaceCreate");
    apply->setAutoDefault(false);
    layout->addWidget(buttons);

    navidog::CqlIndexRequest request;
    request.drop = drop;
    QMap<int, QString> partitionFields;
    const auto rebuild = [&] {
        request.name = name->text().trimmed();
        request.column = column ? column->currentData().toString() : QString{};
        request.kind = indexType ? IndexKind(indexType->currentData().toInt()) : IndexKind::Secondary;
        request.partitionFields = partitionFields.values();
        try {
            preview->setSourceSql(navidog::cqlIndexSql(*profile, node, request));
            apply->setEnabled(!dialog.saving && (!drop || name->text() == node.name));
        } catch (const std::exception& e) {
            preview->setSourceSql({});
            preview->setPlaceholderText(QString::fromUtf8(e.what()));
            apply->setEnabled(false);
        }
    };
    connect(name, &QLineEdit::textChanged, &dialog, rebuild);
    if (indexType) connect(indexType, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, rebuild);
    if (column) {
        connect(column, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, rebuild);
        auto fieldsNode = node;
        fieldsNode.kind = "columns";
        const auto loadId = QUuid::createUuid().toString(QUuid::Id128);
        connect(&service_, &navidog::QueryService::catalogCompleted, &dialog,
                [&, loadId](const QString& id, const navidog::CatalogResult& result) {
            if (id != loadId) return;
            column->clear();
            column->addItem("选择字段");
            if (result.error.isEmpty() && !result.cancelled && !result.truncated) {
                partitionFields.clear();
                for (const auto& field : result.nodes) {
                    const auto role = field.tableProperties.value("cqlColumnKind").toString();
                    if (role == "partition_key")
                        partitionFields.insert(field.tableProperties.value("cqlColumnPosition").toInt(), field.name);
                    column->addItem(field.name + "  ·  " + field.detail, field.name);
                }
                column->setEnabled(column->count() > 1);
            } else {
                message->setText(result.error.isEmpty() ? "未能完整读取表字段。" : result.error);
            }
            rebuild();
        });
        if (!service_.catalog(*profile, fieldsNode, loadId, true)) message->setText("无法读取当前表的字段。");
    }
    bool refresh = false;
    const auto saveId = QUuid::createUuid().toString(QUuid::Id128);
    connect(apply, &QPushButton::clicked, &dialog, [&] {
        if (!service_.changeCqlIndex(*profile, node, request, saveId)) {
            message->setText("请等待当前数据库操作完成。");
            return;
        }
        dialog.saving = true;
        apply->setEnabled(false);
        cancel->setEnabled(false);
        form->setEnabled(false);
        message->setText("正在执行索引操作…");
        refreshWorkspaceActivity();
    });
    connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(&service_, &navidog::QueryService::objectChangeCompleted, &dialog,
            [&](const QString& id, const navidog::CatalogObjectChangeResult& result) {
        if (id != saveId) return;
        dialog.saving = false;
        refreshWorkspaceActivity();
        refresh = result.applied || result.cancelled;
        if (result.applied) {
            status_->setText(drop ? "索引已删除" : "索引已创建。数据库构建完成后可用于查询。");
            dialog.accept();
        } else {
            form->setEnabled(true);
            cancel->setEnabled(true);
            rebuild();
            message->setText(result.cancelled ? "操作已停止，请刷新目录核对索引。" : result.error);
        }
    });
    rebuild();
    name->setFocus();
    dialog.exec();
    if (refresh) navigation_->refreshFolder(profileId, node, "indexes");
}
