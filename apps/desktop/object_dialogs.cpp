#include "navidog/sqlserver_view_rename.hpp"
#include <algorithm>
#include "object_dialogs.hpp"
#include "editor.hpp"
#include "database_action_form.hpp"
#include <QSet>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QStandardItemModel>
#include <QTabWidget>

namespace navidog::ui {
ObjectDetailsDialog::ObjectDetailsDialog(const ConnectionProfile& profile, const CatalogNode& node,
                                         QWidget* parent)
    : Dialog(parent), namespaceDetails_(node.kind == "schema" || node.kind == "database"),
      objectName_(node.name.isEmpty() ? node.object : node.name) {
    const auto& name = objectName_;
    setObjectName("objectPropertiesDialog");
    setWindowTitle(name + " · 属性");
    setAttribute(Qt::WA_DeleteOnClose);
    resize(namespaceDetails_ ? QSize(670, 398) : QSize(760, 475));

    QVBoxLayout* layout;
    QTabWidget* sections = nullptr;
    if (namespaceDetails_) {
        setProperty("databaseAction", true);
        layout = databaseActionForm::layout(*this, node.kind == "database" ? "数据库属性" : "Schema 属性", name);
    } else {
        layout = new QVBoxLayout(this);
        sections = new QTabWidget(this);
        layout->addWidget(sections, 1);
    }
    auto* grid = new ObjectGrid(sections ? static_cast<QWidget*>(sections) : this);
    grid->setObjectName("objectPropertiesGrid");
    properties_ = new QStandardItemModel(grid);
    properties_->setHorizontalHeaderLabels({"属性", "值"});
    grid->setModel(properties_);
    grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    grid->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    grid->horizontalHeader()->setStretchLastSection(true);
    grid->verticalHeader()->hide();
    if (!namespaceDetails_) properties_->appendRow({new QStandardItem("名称"), new QStandardItem(name)});
    properties_->appendRow({new QStandardItem("对象类型"), new QStandardItem(catalogObjectTypeName(node.kind))});
    if (sections) {
        sections->addTab(grid, "属性");
    } else {
        grid->horizontalHeader()->setMinimumSectionSize(156);
        grid->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
        grid->setColumnWidth(0, 178);
        grid->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        grid->verticalHeader()->setMinimumSectionSize(32);
        grid->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        grid->setWordWrap(true);
        grid->setAlternatingRowColors(true);
        grid->setShowGrid(false);
        databaseActionForm::panel(layout, "databaseActionPanel", 1)->addWidget(grid, 1);
    }

    sql_ = new SqlReadOnlyView;
    sql_->setObjectName("objectPropertiesSql");
    sql_->setDatabaseKind(profile.driver);
    sql_->setPlaceholderText("正在读取对象定义…");
    if (namespaceDetails_) {
        sql_->hide();
        sql_->setParent(this);
    } else if (profile.driver == DatabaseKind::MongoDb) {
        sql_->setFormattingEnabled(false);
        auto* panel = sql_->withActions();
        if (auto* format = panel->findChild<QToolButton*>("formatSqlPreview")) format->hide();
        if (auto* copy = panel->findChild<QToolButton*>("copySqlPreview")) copy->setText("复制 JSON");
        sections->addTab(panel, "目录 JSON");
    } else {
        sections->addTab(sql_->withActions(), "SQL 定义");
    }

    status_ = new QLabel("正在读取服务器目录…", this);
    status_->setObjectName("objectPropertiesStatus");
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    status_->setMaximumHeight(90);
    layout->addWidget(status_);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    buttons->button(QDialogButtonBox::Close)->setText("关闭");
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

void ObjectDetailsDialog::showDetails(const CatalogObjectDetails& details) {
    if (!details.properties.isEmpty()) {
        properties_->removeRows(0, properties_->rowCount());
        static const QHash<QString, QString> labels{
            {"default_character_set_name", "默认字符集"}, {"default_collation_name", "默认排序规则"},
            {"owner", "所有者"}, {"encoding", "编码"}, {"datcollate", "排序规则"},
            {"datctype", "字符分类"}, {"datconnlimit", "连接数上限"}, {"state_desc", "状态"},
            {"collation_name", "排序规则"}, {"recovery_model_desc", "恢复模式"},
            {"compatibility_level", "兼容级别"}, {"is_read_only", "只读"},
            {"user_id", "用户 ID"}, {"created", "创建时间"}, {"schema_name", "Schema"},
            {"nspname", "Schema"}, {"datname", "数据库"}, {"username", "用户名"}, {"name", "名称"}};
        static const QSet<QString> identityKeys{"名称", "数据库", "schema", "schema_name", "datname", "nspname", "name", "username"};
        for (const auto& property : details.properties) {
            if (!namespaceDetails_) {
                properties_->appendRow({new QStandardItem(property.first), new QStandardItem(property.second)});
                continue;
            }
            const auto key = property.first.toLower();
            if (identityKeys.contains(key) && (property.second == objectName_ || property.second == "—")) continue;
            auto* label = new QStandardItem(labels.value(key, property.first));
            label->setToolTip(property.first);
            auto* value = new QStandardItem(property.second);
            value->setToolTip(property.second);
            properties_->appendRow({label, value});
        }
    }
    sql_->setSourceSql(details.sql);
    sql_->setPlaceholderText("服务器目录未提供此对象的独立 SQL 定义");
    const auto notice = details.cancelled ? QString("读取已取消") :
        !details.error.isEmpty() ? details.error : details.warning;
    status_->setText(notice.left(1200));
    status_->setToolTip(notice);
    status_->setVisible(!notice.isEmpty());
}

bool confirmObjectDrop(QWidget* parent, const ConnectionProfile& profile, const CatalogNode& node,
                       CatalogObjectChange change, const QString& sql,
                       std::function<bool(ObjectDropFinished)> submit) {
    const bool cascade = change == CatalogObjectChange::DropCascade;
    const auto action = cascade ? QString("级联删除") : QString("删除");
    class DropDialog final : public Dialog {
    public:
        using Dialog::Dialog;
        bool running = false;
        void done(int result) override {
            if (!running) Dialog::done(result);
        }
    } dialog(parent);
    dialog.setObjectName("sourceDropDialog");
    const auto type = isCqlFamily(profile.driver) && node.kind == "view"
        ? QString("物化视图") : catalogObjectTypeName(node.kind);
    dialog.setWindowTitle(action + type);
    dialog.resize(690, 275);
    auto* layout = new QVBoxLayout(&dialog);
    auto message = QString("将%1 %2“%3”。").arg(action, type, node.object);
    if (isCqlFamily(profile.driver) && node.kind == "table")
        message += "表及其数据将永久删除，数据库会检查物化视图依赖。";
    if(node.kind=="package" || node.kind=="packageSpec")message+="删除包头会同时删除包体及包内所有子程序。";
    if(node.kind=="packageBody")message+="仅删除包体，保留包头声明。";
    if (cascade) message += profile.driver == DatabaseKind::Oracle ?
        "数据库会同时删除引用该对象的外键约束。" :
        "这也可能删除其他 Schema 中的依赖对象。";
    auto* summary = new QLabel(message, &dialog);
    summary->setTextFormat(Qt::PlainText);
    summary->setWordWrap(true);
    layout->addWidget(summary);

    auto* preview = new SqlReadOnlyView;
    preview->setObjectName("dropObjectSqlPreview");
    preview->setDatabaseKind(profile.driver);
    preview->setSourceSql(sql + ";");
    layout->addWidget(preview->withActions(), 1);

    auto* confirmation = new TextInput(&dialog);
    confirmation->setObjectName("confirmObjectDrop");
    confirmation->setPlaceholderText("输入对象完整名称");
    layout->addWidget(confirmation);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    auto* remove = buttons->addButton(action, QDialogButtonBox::AcceptRole);
    remove->setObjectName("executeObjectDrop");
    remove->setEnabled(false);
    auto* cancel = buttons->button(QDialogButtonBox::Cancel);
    cancel->setText("取消");
    auto* status = new QLabel(&dialog);
    status->setTextFormat(Qt::PlainText);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    status->setWordWrap(true);
    layout->addWidget(status);
    QObject::connect(confirmation, &QLineEdit::textChanged, remove, [remove, &node](const QString& value) {
        remove->setEnabled(value == node.object);
    });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (dialog.running || confirmation->text() != node.object) return;
        if (!submit) { dialog.accept(); return; }
        const auto setRunning = [&](bool value) {
            dialog.running = value;
            confirmation->setEnabled(!value);
            cancel->setEnabled(!value);
            remove->setEnabled(!value);
        };
        setRunning(true);
        status->setText("正在删除，等待数据库返回结果…");
        const bool started = submit([guard = QPointer<Dialog>(&dialog), setRunning, status](const CatalogObjectChangeResult& result) {
            if (!guard) return;
            setRunning(false);
            if (result.applied) guard->accept();
            else status->setText(result.cancelled ? "删除已停止，请刷新目录核对结果" :
                result.error + (result.diagnostics.isEmpty() ? QString{} : "\n" + result.diagnostics));
        });
        if (!started) {
            setRunning(false);
            status->setText("删除未启动，请检查连接状态后重试。");
        }
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    confirmation->setFocus();
    return dialog.exec() == QDialog::Accepted;
}
std::optional<QString> chooseObjectName(QWidget* parent, const ConnectionProfile& profile, const CatalogNode& node) {
    Dialog dialog(parent);
    dialog.setObjectName("objectRenameDialog");
    dialog.setWindowTitle("重命名" + catalogObjectTypeName(node.kind));
    dialog.resize(695, 285);
    auto* layout = new QVBoxLayout(&dialog);
    auto* input = new TextInput(&dialog);
    input->setObjectName("objectNewName");
    input->setText(node.name);
    input->setPlaceholderText("新名称");
    layout->addWidget(input);
    const bool sqlServerView = profile.driver == DatabaseKind::SQLServer && node.kind == "view";
    SqlReadOnlyView* preview = nullptr;
    if (!sqlServerView) {
        preview = new SqlReadOnlyView;
        preview->setObjectName("objectRenameSql");
        preview->setDatabaseKind(profile.driver);
        layout->addWidget(preview->withActions(), 1);
    }
    auto* notice = new QLabel(&dialog);
    notice->setTextFormat(Qt::PlainText);
    notice->setWordWrap(true);
    if (sqlServerView) layout->addWidget(notice);
    auto* note = new QLabel(sqlServerView
        ? "会在同一事务中更新视图名称和定义，并检查当前数据库中的对象引用。脚本和其他数据库的引用需要另行检查。"
        : "依赖对象或脚本中的名称引用可能需要随之更新。", &dialog);
    note->setWordWrap(true);
    layout->addWidget(note);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    auto* rename = buttons->addButton("重命名", QDialogButtonBox::AcceptRole);
    rename->setObjectName("executeObjectRename");
    layout->addWidget(buttons);
    const auto update = [&] {
        try {
            if (sqlServerView) {
                validateSqlServerViewRename(profile, node, input->text());
                notice->setText(node.schema + "." + node.object + "  →  " + node.schema + "." + input->text());
            } else {
                preview->setSourceSql(catalogObjectChangeSql(profile, node, CatalogObjectChange::Rename, input->text()) + ";");
            }
            rename->setEnabled(true);
        } catch (const std::exception& error) {
            const auto message = QString::fromUtf8(error.what());
            if (sqlServerView) {
                notice->setText(message);
            } else {
                preview->setSourceSql({});
                preview->setPlaceholderText(message);
            }
            rename->setEnabled(false);
        }
    };
    QObject::connect(input, &QLineEdit::textChanged, &dialog, update);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {if (rename->isEnabled()) dialog.accept();});
    update();
    input->selectAll();
    input->setFocus();
    if (dialog.exec()!=QDialog::Accepted) return {};
    return input->text();
}

bool confirmObjectBatchDrop(QWidget* parent, DatabaseKind driver, int count, bool cascade, const QStringList& sql) {
    Dialog dialog(parent);
    dialog.setObjectName("batchObjectDropDialog");
    const auto action = cascade ? QString("批量级联删除") : QString("批量删除");
    dialog.setWindowTitle(action);
    dialog.resize(760,380);
    auto* layout = new QVBoxLayout(&dialog);
    auto info = QString("将%1 %2 个对象。").arg(action).arg(count);
    if(std::any_of(sql.cbegin(),sql.cend(),[](const auto& statement){return statement.startsWith("DROP PACKAGE ") && !statement.startsWith("DROP PACKAGE BODY ");}))info+="每个包的包体和所有包内子程序也会一起删除。";
    if (cascade) info += driver==DatabaseKind::Oracle ? "引用约束将按服务器规则删除。" :
        "依赖对象也可能被删除，范围可能跨 Schema。";
    if (driver==DatabaseKind::Oracle || isMySqlFamily(driver) || usesJdbcCatalog(driver))
        info += "数据库可能逐条提交，失败时会报告已经删除的对象。";
    auto* message = new QLabel(info, &dialog);
    message->setWordWrap(true);
    layout->addWidget(message);
    auto* preview = new SqlReadOnlyView;
    preview->setObjectName("batchDropSqlPreview");
    preview->setDatabaseKind(driver);
    preview->setSourceSql(sql.join(";\n") + ";");
    layout->addWidget(preview->withActions(),1);
    auto* input = new TextInput(&dialog);
    input->setObjectName("confirmBatchObjectDrop");
    const auto phrase = QString("删除 %1").arg(count);
    input->setPlaceholderText("输入「"+phrase+"」确认");
    layout->addWidget(input);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel,&dialog);
    auto* remove = buttons->addButton(action,QDialogButtonBox::AcceptRole);
    remove->setObjectName("executeBatchObjectDrop");
    remove->setEnabled(false);
    QObject::connect(input,&QLineEdit::textChanged,remove,[remove,phrase](const QString& text) {
        remove->setEnabled(text==phrase);
    });
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,[&] {if (input->text()==phrase) dialog.accept();});
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    layout->addWidget(buttons);
    return dialog.exec()==QDialog::Accepted;
}

}
