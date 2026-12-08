#include "quesail/ai_local_cli.hpp"

#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>

namespace quesail {
namespace {
constexpr int outputLimit = 1024 * 1024;

QString submittedReviewId(const QJsonObject &result) {
    return result.value("state") == "pending" ? result.value("id").toString() : QString{};
}

QString submittedReviewFromContent(const QJsonValue &content) {
    if (content.isString())
        return submittedReviewId(QJsonDocument::fromJson(content.toString().toUtf8()).object());
    for (const auto &entry : content.toArray()) {
        const auto block = entry.toObject();
        if (block.value("type") == "text") {
            const auto id = submittedReviewId(QJsonDocument::fromJson(block.value("text").toString().toUtf8()).object());
            if (!id.isEmpty())
                return id;
        }
    }
    return {};
}

QString tomlString(const QString &value) {
    const auto bytes = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(bytes.mid(1, bytes.size() - 2));
}

QStringList bridgeArguments(const QString &directory, const AgentScope &scope, bool requestWriteReview) {
    QStringList args{"--data-dir", directory, "--connection", scope.connection, "--read-only"};
    if (requestWriteReview)
        args << "--allow-review-request";
    if (!scope.database.isEmpty())
        args << "--database" << scope.database;
    if (!scope.schema.isEmpty())
        args << "--schema" << scope.schema;
    args << "mcp";
    return args;
}

QStringList codexArguments(const QString &model, const QString &bridge, const QStringList &bridgeArgs,
                           bool requestWriteReview) {
    QStringList args{"-a", "never", "exec", "--json", "--ephemeral", "--ignore-user-config", "--ignore-rules",
                     "--skip-git-repo-check", "--sandbox", "read-only",
                     "--disable", "shell_tool", "--disable", "unified_exec", "--disable", "unified_exec_tty", "--disable", "apps",
                     "--disable", "hooks", "--disable", "multi_agent", "--disable", "multi_agent_v2", "--disable", "memories",
                     "-c", "web_search=\"disabled\""};
    if (!model.isEmpty())
        args << "--model" << model;
    if (!bridge.isEmpty()) {
        args << "-c" << "mcp_servers.quesail.command=" + tomlString(bridge) <<
                "-c" << "mcp_servers.quesail.args=" + QString::fromUtf8(
                    QJsonDocument(QJsonArray::fromStringList(bridgeArgs)).toJson(QJsonDocument::Compact));
        // This tool only creates a pending proposal. Execution still requires desktop approval.
        if (requestWriteReview)
            args << "-c" << "mcp_servers.quesail.tools.quesail_propose_sql.approval_mode=\"approve\"";
    }
    args << "-";
    return args;
}

QStringList claudeArguments(const QString &model, const QString &bridge, const QStringList &bridgeArgs) {
    QStringList args{"--print", "--output-format", "stream-json", "--verbose", "--include-partial-messages",
                     "--no-session-persistence", "--no-chrome",
                     "--disable-slash-commands", "--setting-sources", "", "--tools", "",
                     "--permission-mode", "dontAsk", "--settings", "{\"disableAllHooks\":true}",
                     "--strict-mcp-config"};
    if (!model.isEmpty())
        args << "--model" << model;
    QJsonObject servers;
    if (!bridge.isEmpty()) {
        servers.insert("quesail", QJsonObject{{"command", bridge}, {"args", QJsonArray::fromStringList(bridgeArgs)}});
        args << "--allowedTools" << "mcp__quesail__*";
    }
    args << "--mcp-config" << QString::fromUtf8(
        QJsonDocument(QJsonObject{{"mcpServers", servers}}).toJson(QJsonDocument::Compact));
    return args;
}
}

QString aiCliExecutable(AiCliKind kind, const QString &configured) {
    if (!configured.trimmed().isEmpty()) {
        const QFileInfo path(configured.trimmed());
        return path.isAbsolute() && path.isFile() && path.isExecutable() ? path.absoluteFilePath() : QString();
    }
    const auto name = kind == AiCliKind::Codex ? QString("codex") : QString("claude");
    auto path = QStandardPaths::findExecutable(name);
#ifdef Q_OS_MACOS
    if (path.isEmpty())
        path = QStandardPaths::findExecutable(name, {"/opt/homebrew/bin", "/usr/local/bin"});
    if (path.isEmpty() && kind == AiCliKind::Codex) {
        const QFileInfo app("/Applications/ChatGPT.app/Contents/Resources/codex-cli/CodexCLI.app/Contents/MacOS/codex");
        if (app.isExecutable())
            path = app.absoluteFilePath();
    }
#endif
    return path;
}

AiLocalCli::AiLocalCli(QObject *parent) : QObject(parent), process_(new QProcess(this)) {
    connect(process_, &QProcess::readyReadStandardOutput, this, &AiLocalCli::collect);
    connect(process_, &QProcess::readyReadStandardError, this, [this] {
        // CLI stderr may contain user config paths or authentication diagnostics.
        process_->readAllStandardError();
    });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart && !cancelled_)
            emit failed(QStringLiteral("无法启动 AI CLI。请确认可执行文件路径和权限。"));
    });
    connect(process_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
        [this](int code, QProcess::ExitStatus status) {
            collect();
            runDirectory_.reset();
            if (cancelled_)
                return;
            if (!error_.isEmpty()) {
                emit failed(error_);
                return;
            }
            if (probe_) {
                if (code == 0 && !output_.trimmed().isEmpty())
                    emit versionReady(QString::fromUtf8(output_.trimmed()).left(200));
                else
                    emit failed(QStringLiteral("AI CLI 未返回版本。"));
                return;
            }
            if (!output_.trimmed().isEmpty()) {
                if (kind_ == AiCliKind::Codex)
                    parseCodexEvent(output_);
                else
                    parseClaudeEvent(output_);
            }
            if (status != QProcess::NormalExit || code != 0 || answer_.trimmed().isEmpty())
                emit failed(QStringLiteral("AI CLI 没有完成请求。请确认已登录、模型可用，且 CLI 版本支持非交互运行。"));
            else
                emit completed(answer_);
        });
}

AiLocalCli::~AiLocalCli() {
    cancel();
    if (process_->state() != QProcess::NotRunning)
        process_->waitForFinished(2000);
}

bool AiLocalCli::active() const {
    return process_->state() != QProcess::NotRunning;
}

void AiLocalCli::probe(AiCliKind kind, const QString &executable) {
    if (active()) {
        emit failed(QStringLiteral("上一轮 AI CLI 尚未退出，请稍后重试。"));
        return;
    }
    start(aiCliExecutable(kind, executable), {"--version"}, {}, true);
}

void AiLocalCli::run(AiCliKind kind, const QString &executable, const QString &model, const QString &prompt,
                     const QString &directory, const AgentScope &scope, bool requestWriteReview, bool finalMessageOnly) {
    if (active()) {
        emit failed(QStringLiteral("上一轮 AI CLI 尚未退出，请稍后重试。"));
        return;
    }
    if (prompt.trimmed().isEmpty() || prompt.toUtf8().size() > 96 * 1024) {
        emit failed(QStringLiteral("发送给 AI CLI 的内容为空或超过大小限制。"));
        return;
    }
    const auto bridge = scope.connection.isEmpty() ? QString() : agentExecutable();
    if (!scope.connection.isEmpty() && bridge.isEmpty()) {
        emit failed(QStringLiteral("找不到提供只读数据库工具的 quesail-cli。"));
        return;
    }
    kind_ = kind;
    finalMessageOnly_ = finalMessageOnly;
    const auto args = bridgeArguments(directory, scope, requestWriteReview);
    start(aiCliExecutable(kind, executable), kind == AiCliKind::Codex ?
        codexArguments(model, bridge, args, requestWriteReview) : claudeArguments(model, bridge, args), prompt.toUtf8(), false);
}

void AiLocalCli::start(const QString &path, const QStringList &arguments, const QByteArray &input, bool probe) {
    if (path.isEmpty()) {
        emit failed(QStringLiteral("找不到 AI CLI。请填写已安装的可执行文件绝对路径。"));
        return;
    }
    runDirectory_ = std::make_unique<QTemporaryDir>();
    if (!runDirectory_->isValid()) {
        emit failed(QStringLiteral("无法创建 AI CLI 的临时工作目录。"));
        return;
    }
    probe_ = probe;
    cancelled_ = false;
    output_.clear();
    answer_.clear();
    reviewCalls_.clear();
    error_.clear();
    process_->setWorkingDirectory(runDirectory_->path());
    process_->start(path, arguments);
    if (!input.isEmpty())
        process_->write(input);
    process_->closeWriteChannel();
    const auto serial = runDirectory_->path();
    QTimer::singleShot(probe ? 10000 : 120000, this, [this, serial] {
        if (active() && runDirectory_ && runDirectory_->path() == serial) {
            error_ = QStringLiteral("AI CLI 运行超时。");
            process_->kill();
        }
    });
}

void AiLocalCli::cancel() {
    if (active()) {
        cancelled_ = true;
        process_->kill();
    }
}

void AiLocalCli::collect() {
    output_ += process_->readAllStandardOutput();
    if (output_.size() > outputLimit) {
        error_ = QStringLiteral("AI CLI 回复超过大小限制。");
        if (active())
            process_->kill();
        output_.clear();
        return;
    }
    if (probe_)
        return;
    int end = 0;
    while ((end = output_.indexOf('\n')) >= 0) {
        if (kind_ == AiCliKind::Codex)
            parseCodexEvent(output_.left(end));
        else
            parseClaudeEvent(output_.left(end));
        output_.remove(0, end + 1);
    }
}

void AiLocalCli::parseCodexEvent(const QByteArray &line) {
    const auto event = QJsonDocument::fromJson(line).object();
    if (finalMessageOnly_ && event.value("type") == "turn.failed")
        answer_.clear();
    if (event.value("type") != "item.completed")
        return;
    const auto item = event.value("item").toObject();
    if (item.value("type") == "agent_message") {
        const auto text = item.value("text").toString();
        if (finalMessageOnly_) {
            answer_ = text.size() < outputLimit ? text : QString{};
            emit answerReset();
            emit answerDelta(answer_);
        } else {
            const auto part = (answer_.isEmpty() ? QString() : QString("\n\n")) + text;
            if (answer_.size() + part.size() < outputLimit) {
                answer_ += part;
                emit answerDelta(part);
            }
        }
        return;
    }
    if (finalMessageOnly_ && item.value("type") == "mcp_tool_call")
        answer_.clear();
    if (item.value("type") != "mcp_tool_call" || item.value("server") != "quesail")
        return;
    const auto name = item.value("tool").toString();
    emit toolObserved(name, item.value("arguments").toObject());
    if (name == "quesail_propose_sql" && item.value("status") == "completed") {
        const auto result = item.value("result").toObject();
        if (result.value("is_error").toBool() || result.value("isError").toBool())
            return;
        auto id = submittedReviewId(result.value("structured_content").toObject());
        if (id.isEmpty())
            id = submittedReviewFromContent(result.value("content"));
        if (!id.isEmpty())
            emit reviewSubmitted(id);
    }
}
void AiLocalCli::parseClaudeEvent(const QByteArray &line) {
    const auto event = QJsonDocument::fromJson(line).object();
    const auto type = event.value("type").toString();
    if (type == "stream_event") {
        const auto fragment = event.value("event").toObject();
        if (fragment.value("type") == "message_start") {
            emit answerReset();
        } else if (fragment.value("type") == "content_block_delta") {
            const auto delta = fragment.value("delta").toObject();
            if (delta.value("type") == "text_delta")
                emit answerDelta(delta.value("text").toString());
        }
        return;
    }
    if (type == "result" || event.contains("result")) {
        if (!event.value("is_error").toBool())
            answer_ = event.value("result").toString();
        return;
    }
    const auto content = event.value("message").toObject().value("content").toArray();
    if (type == "user") {
        for (const auto &entry : content) {
            const auto block = entry.toObject();
            if (block.value("type") != "tool_result" ||
                !reviewCalls_.remove(block.value("tool_use_id").toString()) || block.value("is_error").toBool())
                continue;
            const auto id = submittedReviewFromContent(block.value("content"));
            if (!id.isEmpty())
                emit reviewSubmitted(id);
        }
    }
    if (type != "assistant")
        return;
    for (const auto &entry : content) {
        const auto block = entry.toObject();
        const auto name = block.value("name").toString();
        const QString prefix = "mcp__quesail__";
        if (block.value("type") == "tool_use" && name.startsWith(prefix)) {
            const auto tool = name.mid(prefix.size());
            if (tool == "quesail_propose_sql" && !block.value("id").toString().isEmpty())
                reviewCalls_.insert(block.value("id").toString());
            emit toolObserved(tool, block.value("input").toObject());
        }
    }
}

}
