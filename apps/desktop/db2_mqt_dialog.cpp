#include "main_window.hpp"
#include "data_pane.hpp"
#include "database_action_form.hpp"
#include "navigation_pane.hpp"
#include "query_session_controller.hpp"
#include "quesail/db2_materialized_query.hpp"

#include <QDialogButtonBox>
#include <QUuid>

namespace {
namespace ui = quesail::ui;
namespace appearance = ui::databaseActionForm;
using Action = quesail::Db2MqtAction;

class MqtDialog final : public ui::Dialog {
public:
    using ui::Dialog::Dialog;
    void reject() override { if (!saving) ui::Dialog::reject(); }
    bool saving = false;
};
}

void MainWindow::db2MqtDialog(const QString& id, const quesail::CatalogNode& node, Action action) {
    if (service_.busy() || workspaceCloseFlow_) return;
    const auto profile = databaseToolProfile(id, node);
    if (!profile || profile->readOnly || profile->http.enabled ||
        !quesail::supportsDb2Mqt(profile->driver, node)) return;

    const bool creating = action == Action::Create;
    const bool editing = action == Action::Edit;
    const bool refreshing = action == Action::Refresh;
    const bool dropping = action == Action::Drop;
    const QString title = creating ? "新建物化查询表" : editing ? "编辑物化查询表属性" : refreshing ? "刷新物化查询表" : "删除物化查询表";
    MqtDialog dialog(this);
    dialog.setObjectName("db2MqtDialog");
    dialog.setProperty("databaseAction", true);
    dialog.setWindowTitle(title);
    dialog.resize(730, creating ? 680 : 440);
    auto* layout = appearance::layout(dialog, title, profile->name + " / " + node.schema +
        (creating ? QString{} : " / " + node.object));
    ui::TextInput *name = nullptr, *confirmation = nullptr;
    ui::MultiLineInput* comment = nullptr;
    ui::Select* mode = nullptr;
    ui::CheckBox *populate = nullptr, *optimization = nullptr;
    SqlEditor* source = nullptr;
    if (creating || editing || dropping) {
        auto* fields = ui::connectionForm::section(layout, "设置", "sliders-horizontal");
        if (creating) {
            name = new ui::TextInput;
            name->setObjectName("db2MqtName");
            name->setProperty("databaseActionInput", true);
            fields->addRow("名称", name);
            source = new SqlEditor;
            source->setObjectName("db2MqtFullselect");
            source->setDatabaseContext(*profile, profile->database, node.schema);
            source->setPlaceholderText("SELECT column_name FROM schema.table_name");
            source->setMinimumHeight(104);
            source->setMaximumHeight(150);
            fields->addRow("查询", source);
            mode = new ui::Select;
            mode->setObjectName("db2MqtRefreshMode");
            mode->addItems({"延迟刷新", "立即刷新"});
            fields->addRow("刷新模式", mode);
            populate = new ui::CheckBox("创建后填充数据");
            populate->setChecked(true);
            fields->addRow({}, populate);
            optimization = new ui::CheckBox("允许优化器使用此表");
            fields->addRow({}, optimization);
        }
        if (creating || editing) {
            comment = new ui::MultiLineInput;
            comment->setObjectName("db2MqtComment");
            comment->setMaximumHeight(72);
            fields->addRow("注释", comment);
        }
        if (dropping) {
            confirmation = new ui::TextInput;
            confirmation->setObjectName("confirmNamespaceDrop");
            confirmation->setPlaceholderText("输入完整表名");
            fields->addRow("确认表名", confirmation);
        }
    }
    const QString help = creating ? "延迟刷新由手动操作更新快照。立即刷新由 Db2 在写入源表时维护。"
        : refreshing ? "Db2 会重新计算物化查询表的数据。"
        : dropping ? "删除会移除这张物化查询表及其数据，依赖对象可能失效。" : QString{};
    if (!help.isEmpty()) layout->addWidget(appearance::message(help, dropping ? "databaseActionWarningText" : "databaseActionHint"));
    auto* preview = appearance::sqlPreview(layout, profile->driver, "db2MqtSqlPreview");
    auto* feedback = appearance::message({});
    feedback->setObjectName("db2MqtStatus");
    layout->addWidget(feedback);
    auto* buttons = new QDialogButtonBox(&dialog);
    auto* close = buttons->addButton("取消", QDialogButtonBox::RejectRole);
    auto* submit = buttons->addButton(creating ? "创建" : editing ? "保存修改" : refreshing ? "刷新数据" : "删除物化查询表",
                                     QDialogButtonBox::AcceptRole);
    submit->setObjectName(dropping ? "executeNamespaceDrop" : "executeNamespaceCreate");
    submit->setAutoDefault(false);
    layout->addWidget(buttons);

    quesail::Db2MqtRequest request;
    request.action = action;
    bool ready = !editing;
    const auto readId = QUuid::createUuid().toString(QUuid::Id128);
    const auto saveId = QUuid::createUuid().toString(QUuid::Id128);
    const auto report = [&](const QString& text, bool error = false) {
        feedback->setText(text);
        feedback->setVisible(!text.isEmpty());
        feedback->setStyleSheet(error ? "QLabel { color: #a22b2b; }" : QString{});
    };
    const auto rebuild = [&] {
        submit->setEnabled(false);
        close->setEnabled(!dialog.saving);
        if (!ready || dialog.saving) return;
        if (comment) request.comment = comment->toPlainText();
        if (creating) {
            request.name = name->text().trimmed();
            request.fullselect = source->toPlainText();
            request.immediate = mode->currentIndex() == 1;
            request.populate = populate->isChecked();
            request.optimize = optimization->isChecked();
        }
        try {
            const auto sql = quesail::db2MqtStatements(*profile, node, request);
            preview->setSourceSql(sql.join(";\n\n") + ';');
            submit->setEnabled((!editing || request.comment != request.expectedComment) &&
                               (!confirmation || confirmation->text() == node.object));
        } catch (const std::exception& error) {
            preview->setSourceSql({});
            preview->setPlaceholderText(QString::fromUtf8(error.what()));
        }
    };
    if (creating) {
        connect(name, &QLineEdit::textChanged, &dialog, rebuild);
        connect(source, &QPlainTextEdit::textChanged, &dialog, rebuild);
        connect(mode, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, rebuild);
        connect(populate, &QCheckBox::toggled, &dialog, rebuild);
        connect(optimization, &QCheckBox::toggled, &dialog, rebuild);
    }
    if (comment) connect(comment, &QPlainTextEdit::textChanged, &dialog, rebuild);
    if (confirmation) connect(confirmation, &QLineEdit::textChanged, &dialog, rebuild);
    connect(close, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(&service_, &quesail::QueryService::objectDetailsCompleted, &dialog,
        [&](const QString& requestId, const quesail::CatalogObjectDetails& details) {
            if (requestId != readId || !editing) return;
            if (details.cancelled || !details.error.isEmpty()) {
                report(details.error.isEmpty() ? QString("属性读取已停止。") : details.error, true);
                return;
            }
            request.expectedAlterTime = details.settings.value("alterTime").toString();
            request.expectedComment = details.settings.value("comment").toString();
            comment->setPlainText(request.expectedComment);
            comment->setEnabled(true);
            ready = true;
            report({});
            rebuild();
        });
    connect(submit, &QPushButton::clicked, &dialog, [&] {
        if (!submit->isEnabled()) return;
        if (dropping && querySessions_->hasActiveTransaction(id, &profile->database)) {
            report("请先结束此数据库的活动事务。", true);
            return;
        }
        if (!service_.changeDb2Mqt(*profile, node, request, saveId)) {
            report("存在正在执行的操作，请稍后再试。", true);
            return;
        }
        dialog.saving = true;
        rebuild();
        report("正在执行 Db2 操作…");
    });
    connect(&service_, &quesail::QueryService::objectChangeCompleted, &dialog,
        [&](const QString& requestId, const quesail::CatalogObjectChangeResult& result) {
            if (requestId != saveId) return;
            dialog.saving = false;
            if (result.applied) {
                dialog.accept();
                return;
            }
            rebuild();
            report(result.error.isEmpty() ? QString("操作已停止。") : result.error, true);
        });
    if (editing) {
        comment->setEnabled(false);
        report("正在读取物化查询表属性…");
        if (!service_.objectDetails(*profile, node, readId)) return;
    }
    rebuild();
    if (dialog.exec() != QDialog::Accepted) return;
    navigation_->refreshFolder(id, node, "materializedViews");
    if (refreshing || dropping) {
        for (int i = 0; i < tabs_->count(); ++i)
            if (auto* pane = qobject_cast<DataPane*>(tabs_->widget(i)); pane && pane->matchesTable(id, node))
                pane->invalidateTable();
    }
}
