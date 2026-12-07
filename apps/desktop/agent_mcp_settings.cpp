#include "agent_mcp_settings.hpp"
#include "components.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/agent_review.hpp"
#include "quesail/agent_desktop.hpp"
#include <QTreeWidget>
#include "quesail/local_store.hpp"
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QProcess>
#include <QScrollArea>
#include <QStandardItemModel>

using namespace quesail;
using namespace quesail::ui;

namespace {

QLabel *label(const QString &text = {}) {
    auto *result = new QLabel(text);
    result->setTextFormat(Qt::PlainText);
    result->setTextInteractionFlags(Qt::TextSelectableByMouse);
    result->setWordWrap(true);
    return result;
}

void showCapabilities(QWidget *parent, const QString &workspace) {
    Dialog dialog(parent);
    dialog.setWindowTitle("MCP 工具与审计");
    dialog.resize(620, 560);
    auto *layout = new QVBoxLayout(&dialog);
    AgentPreferences preferences;
    try { preferences = loadAgentPreferences(workspace); } catch (const std::exception &) {}
    layout->addWidget(label("关闭工具后，新的调用会在服务端被拒绝。客户端可刷新工具列表。"));
    auto *scroll = new QScrollArea(&dialog);
    scroll->setWidgetResizable(true);
    auto *toolList = new QWidget(scroll);
    auto *toolsLayout = new QVBoxLayout(toolList);
    scroll->setWidget(toolList);
    layout->addWidget(scroll, 1);
    QVector<QPair<QString, CheckBox *>> controls;
    auto available = agentToolDefinitions();
    for (const auto &entry : agentSessionTools())
        available.append(entry);
    for (const auto &entry : agentReviewTools())
        available.append(entry);
    for (const auto &entry : agentDesktopTools())
        available.append(entry);
    for (const auto &definition : std::as_const(available)) {
        const auto item = definition.toObject();
        const auto name = item.value("name").toString();
        auto *check = new CheckBox(name);
        check->setChecked(!preferences.disabledTools.contains(name));
        check->setToolTip(item.value("description").toString());
        toolsLayout->addWidget(check);
        controls.append({name, check});
    }
    toolsLayout->addStretch();
    auto *audit = new CheckBox("记录工具调用");
    audit->setChecked(preferences.audit);
    audit->setToolTip("记录时间、客户端、连接、工具、耗时和结果状态");
    auto *count = new NumberInput;
    count->setRange(10, 500);
    count->setValue(preferences.auditLimit);
    auto *desktop = new CheckBox("允许 MCP / CLI 在桌面打开对象或 SQL 草稿");
    desktop->setChecked(preferences.desktopControls);
    auto *form = new QFormLayout;
    form->addRow(desktop);
    form->addRow(audit);
    form->addRow("最多保留记录", count);
    layout->addLayout(form);
    auto *feedback = label();
    layout->addWidget(feedback);
    auto *buttons = new FormButtons(&dialog);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        preferences.audit = audit->isChecked();
        preferences.desktopControls = desktop->isChecked();
        preferences.auditLimit = count->value();
        preferences.disabledTools.clear();
        for (const auto &entry : std::as_const(controls))
            if (!entry.second->isChecked())
                preferences.disabledTools.append(entry.first);
        try {
            saveAgentPreferences(workspace, preferences);
            dialog.accept();
        } catch (const std::exception &) {
            feedback->setText("无法保存 MCP 权限。");
        }
    });
    dialog.exec();
}

void showAudit(QWidget *parent, const QString &workspace) {
    Dialog dialog(parent);
    dialog.setWindowTitle("MCP 调用历史");
    dialog.resize(865, 480);
    auto *layout = new QVBoxLayout(&dialog);
    auto *grid = new ObjectGrid;
    grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    grid->setSelectionBehavior(QAbstractItemView::SelectRows);
    auto *model = new QStandardItemModel(grid);
    grid->setModel(model);
    layout->addWidget(grid, 1);
    auto *status = label();
    layout->addWidget(status);
    auto *actions = new QHBoxLayout;
    auto *refresh = new PushButton("刷新");
    auto *clear = new PushButton("清空历史");
    auto *close = new PushButton("关闭");
    actions->addWidget(refresh);
    actions->addWidget(clear);
    actions->addStretch();
    actions->addWidget(close);
    layout->addLayout(actions);
    const auto populate = [&] {
        model->clear();
        model->setHorizontalHeaderLabels({"时间", "传输", "客户端", "工具", "连接", "状态", "耗时"});
        try {
            const auto records = agentAuditHistory(workspace);
            for (int index = records.size() - 1; index >= 0; --index) {
                const auto entry = records.at(index).toObject();
                QList<QStandardItem *> row;
                row.append(new QStandardItem(QDateTime::fromString(entry.value("time").toString(), Qt::ISODateWithMs)
                     .toLocalTime().toString("yyyy-MM-dd HH:mm:ss")));
                for (const auto &key : {"transport", "client", "tool", "connection", "state"})
                    row.append(new QStandardItem(entry.value(key).toString()));
                row.append(new QStandardItem(QString("%1 ms").arg(entry.value("elapsedMs").toInt())));
                model->appendRow(row);
            }
            status->setText(records.isEmpty() ? "暂无记录。可在工具权限中开启记录。" :
                QString("%1 条调用").arg(records.size()));
        } catch (const std::exception &) {
            status->setText("调用历史无法读取。");
        }
        grid->resizeColumnsToContents();
    };
    QObject::connect(refresh, &QPushButton::clicked, &dialog, populate);
    QObject::connect(clear, &QPushButton::clicked, &dialog, [&] {
        try { clearAgentAudit(workspace); populate(); }
        catch (const std::exception &) { status->setText("无法清空调用历史。"); }
    });
    QObject::connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    populate();
    dialog.exec();
}

class McpSettings final : public QWidget {
public:
    McpSettings(QString directory, QWidget *parent)
        : QWidget(parent), directory_(std::move(directory)), workspace_(localStorePath(directory_)),
          service_(new QProcess(this)) {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(8);
        auto *transport = new Select;
        transport->setAccessibleName("MCP 传输");
        transport->addItem("stdio", false);
        transport->addItem("Streamable HTTP", true);
        auto *format = new Select;
        format->setAccessibleName("MCP 配置格式");
        format->addItem("通用 JSON", false);
        format->addItem("Codex TOML", true);
        auto *copy = new PushButton("复制配置");
        copy->setObjectName("aiCopyMcpConfig");
        auto *configRow = new QHBoxLayout;
        configRow->addWidget(transport, 1);
        configRow->addWidget(format, 1);
        configRow->addWidget(copy);
        layout->addLayout(configRow);

        auto *http = new QWidget;
        auto *httpLayout = new QHBoxLayout(http);
        httpLayout->setContentsMargins(0, 0, 0, 0);
        auto *port = new NumberInput;
        port->setRange(0, 65535);
        port->setValue(5225);
        port->setAccessibleName("HTTP 端口，0 为自动");
        auto *start = new PushButton("启动 HTTP");
        auto *rotate = new PushButton("轮换令牌");
        httpLayout->addWidget(label("端口"));
        httpLayout->addWidget(port, 1);
        httpLayout->addWidget(start);
        httpLayout->addWidget(rotate);
        layout->addWidget(http);
        http->hide();

        auto *settings = new QHBoxLayout;
        auto *capabilities = new PushButton("工具权限");
        auto *audit = new PushButton("调用历史");
        settings->addWidget(capabilities);
        settings->addWidget(audit);
        layout->addLayout(settings);
        status_ = label("复制配置后，在 MCP 客户端添加 Quesail。");
        layout->addWidget(status_);
        connect(capabilities, &QPushButton::clicked, this, [this] { showCapabilities(this, workspace_); });
        connect(audit, &QPushButton::clicked, this, [this] { showAudit(this, workspace_); });
        connect(transport, qOverload<int>(&QComboBox::currentIndexChanged), this, [http, transport] {
            http->setVisible(transport->currentData().toBool());
        });
        connect(copy, &QPushButton::clicked, this, [this, transport, format, port] {
            try {
                QString text;
                if (transport->currentData().toBool()) {
                    const auto key = agentHttpToken(workspace_);
                    const auto selectedPort = actualPort_ > 0 ? actualPort_ : port->value();
                    if (!validAgentHttpToken(key) || selectedPort == 0) {
                        status_->setText("请先启动 HTTP 服务以获取端口和令牌。");
                        return;
                    }
                    text = format->currentData().toBool() ? agentHttpCodexConfig(selectedPort, key) :
                        QString::fromUtf8(QJsonDocument(agentHttpConfig(selectedPort, key)).toJson(QJsonDocument::Indented));
                } else {
                    const auto executable = agentExecutable();
                    if (executable.isEmpty()) {
                        status_->setText("安装包中找不到 quesail-cli。");
                        return;
                    }
                    text = format->currentData().toBool() ? agentCodexConfig(executable, directory_) :
                        QString::fromUtf8(QJsonDocument(agentClientConfig(executable, directory_)).toJson(QJsonDocument::Indented));
                }
                QApplication::clipboard()->setText(text);
                status_->setText("MCP 配置已复制。");
            } catch (const std::exception &) {
                status_->setText("无法读取 MCP 配置。");
            }
        });
        connect(start, &QPushButton::clicked, this, [this, port] {
            if (service_->state() != QProcess::NotRunning) {
                service_->terminate();
                return;
            }
            const auto executable = agentExecutable();
            if (executable.isEmpty()) {
                status_->setText("找不到 quesail-cli。");
                return;
            }
            try {
                if (!validAgentHttpToken(agentHttpToken(workspace_)))
                    rotateAgentHttpToken(workspace_);
                service_->start(executable, {"--data-dir", directory_, "--port", QString::number(port->value()), "serve"});
                status_->setText("正在启动本机 HTTP MCP…");
            } catch (const std::exception &) {
                status_->setText("无法保存本机 HTTP MCP 令牌。");
            }
        });
        connect(rotate, &QPushButton::clicked, this, [this] {
            try {
                rotateAgentHttpToken(workspace_);
                status_->setText("令牌已轮换。请重新复制 HTTP 配置。");
            } catch (const std::exception &) {
                status_->setText("令牌轮换失败。");
            }
        });
        connect(service_, &QProcess::readyReadStandardOutput, this, [this, port, start] {
            while (service_->canReadLine()) {
                const auto info = QJsonDocument::fromJson(service_->readLine()).object();
                actualPort_ = info.value("port").toInt();
                if (actualPort_) {
                    start->setText("停止 HTTP");
                    port->setEnabled(false);
                    status_->setText(QString("监听 127.0.0.1:%1").arg(actualPort_));
                }
            }
        });
        connect(service_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, port, start](int code, QProcess::ExitStatus exit) {
                const bool started = actualPort_ > 0;
                actualPort_ = 0;
                start->setText("启动 HTTP");
                port->setEnabled(true);
                status_->setText(started ? "本机 HTTP MCP 已停止。" :
                    (code || exit != QProcess::NormalExit) ? "HTTP MCP 启动失败。请检查端口。" : "HTTP MCP 已退出。");
            });
        connect(service_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart)
                status_->setText("无法启动 quesail-cli。");
        });
    }

    ~McpSettings() override {
        if (service_->state() != QProcess::NotRunning) {
            service_->terminate();
            if (!service_->waitForFinished(500)) {
                service_->kill();
                service_->waitForFinished(1000);
            }
        }
    }

private:
    QString directory_, workspace_;
    QProcess *service_;
    QLabel *status_;
    int actualPort_ = 0;
};

}

QWidget *createAgentMcpSettings(const QString &directory, QWidget *parent) {
    return new McpSettings(directory, parent);
}

bool editAgentDatabaseScopes(QWidget *parent, const QString &initial, bool readPermission, QJsonObject &scopes) {
    Dialog dialog(parent);
    dialog.setWindowTitle("授权数据库范围");
    dialog.resize(540, 390);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(label("可添加允许访问的数据库。列表为空时使用连接配置的初始数据库。"));
    auto *list = new QTreeWidget;
    list->setRootIsDecorated(false);
    list->setHeaderLabels({"数据库", "权限"});
    layout->addWidget(list, 1);
    QJsonObject working = scopes;
    auto *entry = new TextInput;
    entry->setPlaceholderText(initial.isEmpty() ? "数据库名称" : initial);
    entry->setMaxLength(256);
    auto *permission = new Select;
    permission->addItem("仅结构", "schema");
    if (readPermission)
        permission->addItem("只读查询", "read-only");
    auto *add = new PushButton("加入范围");
    auto *remove = new PushButton("移除");
    auto *row = new QHBoxLayout;
    row->addWidget(entry, 1);
    row->addWidget(permission);
    row->addWidget(add);
    row->addWidget(remove);
    layout->addLayout(row);
    auto *buttons = new FormButtons(&dialog);
    layout->addWidget(buttons);
    const auto populate = [&] {
        list->clear();
        for (auto it = working.begin(); it != working.end(); ++it)
            new QTreeWidgetItem(list, {it.key(), it.value() == "read-only" && readPermission ? "只读查询" : "仅结构"});
    };
    populate();
    QObject::connect(add, &QPushButton::clicked, &dialog, [&] {
        const auto name = entry->text().trimmed();
        if (!name.isEmpty() && working.size() < 64) {
            working.insert(name, permission->currentData().toString());
            entry->clear();
            populate();
        }
    });
    QObject::connect(remove, &QPushButton::clicked, &dialog, [&] {
        if (auto *item = list->currentItem()) {
            working.remove(item->text(0));
            populate();
        }
    });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return false;
    scopes = working;
    return true;
}
