#include "quesail/brand_compatibility.hpp"
#include "redis_tools_dialog.hpp"
#include "components.hpp"
#include "message_dialog.hpp"
#include "quesail/query_service.hpp"
#include "result_model.hpp"

#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QProcess>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSortFilterProxyModel>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTemporaryDir>
#include <utility>
#include <QTableView>
#include <QTabWidget>
#include <QTimer>
#include <QUuid>

namespace {
using namespace quesail;
using ui::Button;
using Icon = ui::QuickActionIcon;
using Op = RedisOperation;
constexpr int keyLimit = 200;
constexpr qint64 backupLimit = 8 * 1024 * 1024;
constexpr qint64 jsonLimit = 12 * 1024 * 1024;

QLabel *label(const QString &text = {}) {
    auto *item = new QLabel(text);
    item->setTextFormat(Qt::PlainText);
    item->setWordWrap(true);
    return item;
}

QString redisExecutable(const QString &name) {
    const auto executable = QStandardPaths::findExecutable(name);
#ifdef Q_OS_MACOS
    if (executable.isEmpty())
        return QStandardPaths::findExecutable(name, {"/opt/homebrew/bin", "/usr/local/bin"});
#endif
    return executable;
}

QJsonObject backupEntry(const RedisKeySnapshot &entry) {
    return {{"key", QString::fromLatin1(entry.key.toBase64())}, {"dump", QString::fromLatin1(entry.dump.toBase64())},
            {"expiresAtMs", QString::number(entry.expiresAtMs)}};
}

QVector<RedisKeySnapshot> readBackup(QFile &file) {
    if (!file.open(QIODevice::ReadOnly) || file.size() > jsonLimit) return {};
    const auto bytes = file.read(jsonLimit + 1);
    if (bytes.size() > jsonLimit || !file.atEnd()) return {};
    const auto root = QJsonDocument::fromJson(bytes).object();
    if (!quesail::acceptsProductFormat(root.value("format").toString(), "redis-backup") || root.value("version") != QJsonValue(1) ||
        !root.value("entries").isArray()) return {};
    const auto entries = root.value("entries").toArray();
    if (entries.isEmpty() || entries.size() > keyLimit) return {};
    QVector<RedisKeySnapshot> snapshots;
    QSet<QByteArray> keys;
    qint64 size = 0;
    for (const auto &item : entries) {
        const auto entry = item.toObject();
        if (!entry.value("key").isString() || !entry.value("dump").isString() ||
            !entry.value("expiresAtMs").isString()) return {};
        const auto key = QByteArray::fromBase64Encoding(entry.value("key").toString().toLatin1(),
                                                       QByteArray::AbortOnBase64DecodingErrors);
        const auto dump = QByteArray::fromBase64Encoding(entry.value("dump").toString().toLatin1(),
                                                        QByteArray::AbortOnBase64DecodingErrors);
        bool ok = false;
        const auto expiry = entry.value("expiresAtMs").toString().toLongLong(&ok);
        if (!key || !dump || !ok || key.decoded.size() > 4096 || dump.decoded.isEmpty() ||
            expiry < -1 || keys.contains(key.decoded)) return {};
        size += key.decoded.size() + dump.decoded.size();
        if (size > backupLimit) return {};
        keys.insert(key.decoded);
        snapshots.append({key.decoded, dump.decoded, expiry});
    }
    return snapshots;
}

class RedisToolsDialog final : public ui::Dialog {
public:
    RedisToolsDialog(QWidget *parent, QueryService &service, QString profileId, QString title, QString database,
                     bool readOnly, QVector<QByteArray> keys, std::function<std::optional<ConnectionProfile>()> resolve)
        : ui::Dialog(parent), service_(&service), profileId_(std::move(profileId)), title_(std::move(title)),
          database_(std::move(database)), readOnly_(readOnly), keys_(std::move(keys)), resolve_(std::move(resolve)),
          session_(QUuid::createUuid().toString(QUuid::WithoutBraces)) {
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle("Redis 工具");
        setObjectName("redisTools");
        resize(850, 610);
        auto *layout = new QVBoxLayout(this);
        auto *heading = label(target());
        auto font = heading->font();
        font.setBold(true);
        heading->setFont(font);
        layout->addWidget(heading);
        tabs_ = new QTabWidget;
        tabs_->setObjectName("redisToolsTabs");
        layout->addWidget(tabs_);
        addDiagnostics();
        addTransfer();
        status_ = label();
        status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(status_);
        auto *table = new QTableView;
        table->setObjectName("redisToolsResults");
        model_ = new ResultModel(table);
        auto *sortable = new QSortFilterProxyModel(table);
        sortable->setSourceModel(model_);
        sortable->setSortRole(Qt::UserRole);
        table->setModel(sortable);
        table->horizontalHeader()->setSortIndicator(-1, Qt::AscendingOrder);
        table->setSortingEnabled(true);
        table->setAlternatingRowColors(true);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->horizontalHeader()->setStretchLastSection(true);
        table->verticalHeader()->hide();
        layout->addWidget(table, 1);
        auto *actions = new QHBoxLayout;
        quesail::ui::compactToolbarRow(actions, 0, 0, 0);
        actions->addStretch();
        stop_ = button(actions, "停止", "redisToolsStop", Icon::Stop, [this] { stop(); });
        stop_->setEnabled(false);
        button(actions, "关闭", "redisToolsClose", Icon::Close, [this] { close(); });
        layout->addLayout(actions);
        refresh_.setInterval(5000);
        connect(&refresh_, &QTimer::timeout, this, [this] {
            if (tabs_->currentIndex() == 0 && isVisible() && !busy_) operation(Op::Info);
        });
        connect(tabs_, &QTabWidget::currentChanged, this, [this] {
            if (tabs_->currentIndex() != 0) live_->setChecked(false);
        });
        connect(&service, &QueryService::completed, this, [this](const QueryOutcome &result) {
            if (result.sessionId == session_) complete(result.result);
            else if (result.sessionId == scratchSession_) finishRdbLoad(result.result);
        });
        connect(&service, &QueryService::previewReady, this, [this](const QString &id, const QueryResult &batch) {
            if (id != session_ || !busy_) return;
            if (model_->columnCount()) model_->appendPreview(batch);
            else model_->setResult(batch);
        });
    }

    ~RedisToolsDialog() override {
        if (service_) service_->disconnectSession(profileId_, database_, session_);
        disposeScratch();
        if (checker_.state() != QProcess::NotRunning) {
            checker_.kill();
            checker_.waitForFinished(100);
        }
    }

    void openPage(RedisToolsPage page) {
        if (busy_) return;
        wholeDatabase_=page==RedisToolsPage::DatabaseExport;
        const bool canExport=wholeDatabase_ || (!keys_.isEmpty() && keys_.size()<=keyLimit);
        exportJson_->setEnabled(canExport);
        exportCsvButton_->setEnabled(canExport);
        transferScope_->setText(wholeDatabase_
            ? "扫描当前逻辑库以导出键、序列化值和过期时间。单次最多 200 个键、8 MiB。"
            : QString("导出当前已加载的 %1 个键。单次最多 200 个键、8 MiB。").arg(keys_.size()));
        tabs_->setCurrentIndex(wholeDatabase_ ? 1 : 0);
        if (page==RedisToolsPage::DatabaseProperties) operation(Op::DatabaseProperties);
    }

private:
    QString target() const {
        return QString("%1 · db%2%3").arg(title_, database_, readOnly_ ? " · 只读" : "");
    }

    Button *button(QHBoxLayout *row, const QString &text, const QString &name, Icon icon,
                   std::function<void()> action) {
        auto *control = new Button(text, name, icon);
        connect(control, &Button::clicked, this, std::move(action));
        row->addWidget(control);
        return control;
    }

    void addDiagnostics() {
        auto *tab = new QWidget;
        auto *layout = new QVBoxLayout(tab);
        auto *actions = new QHBoxLayout;
        quesail::ui::compactToolbarRow(actions, 0, 0, 0);
        button(actions, "实例指标", "redisMetrics", Icon::Info, [this] { operation(Op::Info); });
        live_ = new ui::CheckBox("每 5 秒刷新");
        connect(live_, &QCheckBox::toggled, this, [this](bool on) {
            if (!on) refresh_.stop();
            else { operation(Op::Info); refresh_.start(); }
        });
        actions->addWidget(live_);
        actions->addStretch();
        button(actions, "槽位拓扑", "redisTopology", Icon::Network, [this] { operation(Op::Topology); });
        button(actions, "慢日志", "redisSlowlog", Icon::Document, [this] { run({}, "SLOWLOG GET 20"); });
        button(actions, "客户端", "redisClients", Icon::Users, [this] { run({}, "CLIENT LIST"); });
        layout->addLayout(actions);
        auto *analysis = new QHBoxLayout;
        pattern_ = new ui::TextInput;
        pattern_->setAccessibleName("采样匹配模式");
        pattern_->setPlaceholderText("采样匹配模式，如 cache:*");
        pattern_->setMaxLength(1024);
        analysis->addWidget(pattern_, 1);
        button(analysis, "采样大键与热度", "redisKeyAnalysis", Icon::Search, [this] {
            RedisOperationRequest request;
            request.operation = Op::Analyze;
            request.pattern = pattern_->text().toUtf8();
            request.number = 200;
            run(request);
        });
        auto *monitor = button(analysis, "监听 5 秒", "redisMonitor", Icon::Debug, [this] {
            if (busy_) return;
            if (ui::MessageDialog::question(this, "Redis MONITOR",
                    "监听会增加实例负载。收集最多 100 行命令名，不保留参数。开始监听？",
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
            RedisOperationRequest request;
            request.operation = Op::Monitor;
            request.number = 5;
            run(request, {}, 100);
        });
        monitor->setEnabled(!readOnly_);
        layout->addLayout(analysis);
        auto *summary = new QHBoxLayout;
        const QStringList names{"命令 / 秒", "已用内存", "客户端", "命中率", "网络入 / 出"};
        for (const auto &name : names) {
            auto *tile = new QFrame;
            tile->setFrameShape(QFrame::StyledPanel);
            auto *contents = new QVBoxLayout(tile);
            contents->setContentsMargins(10, 6, 10, 6);
            contents->addWidget(label(name));
            auto *value = label("—");
            auto font = value->font();
            font.setBold(true);
            value->setFont(font);
            contents->addWidget(value);
            metrics_.append(value);
            summary->addWidget(tile, 1);
        }
        layout->addLayout(summary);
        layout->addWidget(label("指标汇总主节点。大键按采样内存排序，点击列标题可按 LFU 计数查看。"));
        tabs_->addTab(tab, "诊断");
    }

    void addTransfer() {
        auto *tab = new QWidget;
        auto *layout = new QVBoxLayout(tab);
        auto *actions = new QHBoxLayout;
        quesail::ui::compactToolbarRow(actions, 0, 0, 0);
        exportJson_ = button(actions, "导出 JSON", "redisExportJson", Icon::Export, [this] { exportBackup(false); });
        exportCsvButton_ = button(actions, "导出 CSV", "redisExportCsv", Icon::Export, [this] { exportBackup(true); });
        auto *import = button(actions, "导入 JSON", "redisImportJson", Icon::Import, [this] { importBackup(); });
        button(actions, "分析 RDB", "redisInspectRdb", Icon::Search, [this] { inspectRdb(false); });
        auto *restore = button(actions, "恢复 RDB", "redisRestoreRdb", Icon::Import, [this] { inspectRdb(true); });
        restore->setEnabled(!readOnly_);
        actions->addStretch();
        import->setEnabled(!readOnly_);
        layout->addLayout(actions);
        transferScope_=label();
        layout->addWidget(transferScope_);
        layout->addWidget(label("导入保留绝对过期时间，跳过已存在及已过期的键。离线分析使用本机 redis-check-rdb。恢复支持仅含 db0 的 RDB。"));
        tabs_->addTab(tab, "数据交换");
    }

    void setBusy(bool busy, const QString &status) {
        busy_ = busy;
        stop_->setEnabled(busy);
        status_->setText(status);
    }

    void stop() {
        if (checker_.state() != QProcess::NotRunning) checker_.kill();
        else if (scratchDir_) {
            disposeScratch();
            setBusy(false, "RDB 恢复预检已停止");
        } else if (service_) service_->cancelQuery(profileId_, database_, session_);
        live_->setChecked(false);
    }

    void operation(Op op) {
        RedisOperationRequest request;
        request.operation = op;
        run(request, {}, 5000);
    }

    bool run(std::optional<RedisOperationRequest> request, const QString &command = {}, int maxRows = keyLimit) {
        if (busy_ || !service_) return false;
        const auto resolved = resolve_();
        if (!resolved) { status_->setText("连接已取消或不可用"); return false; }
        auto profile = *resolved;
        profile.database = database_;
        profile.advanced.initialSql.clear();
        QueryExecutionOptions options;
        options.sessionId = session_;
        options.redisOperation = request;
        QueryLimits limits;
        limits.maxRows = maxRows;
        if (!service_->run(profile, command, limits, options)) {
            status_->setText("连接正忙，请稍后重试");
            return false;
        }
        activeOp_ = request ? std::optional<Op>(request->operation) : std::nullopt;
        model_->setResult({});
        setBusy(true, "正在执行…");
        return true;
    }

    void updateMetrics(const QueryResult &result) {
        if (!result.error.isEmpty() || result.cancelled) return;
        QHash<QString, double> totals;
        for (const auto &row : result.rows)
            if (row.size() == 3) totals[row.at(1).toString()] += row.at(2).toDouble();
        const double hits = totals.value("keyspace_hits"), misses = totals.value("keyspace_misses");
        metrics_[0]->setText(QString::number(totals.value("instantaneous_ops_per_sec"), 'f', 0));
        metrics_[1]->setText(QString::number(totals.value("used_memory") / (1024.0 * 1024.0), 'f', 2) + " MiB");
        metrics_[2]->setText(QString::number(totals.value("connected_clients"), 'f', 0));
        metrics_[3]->setText(hits + misses > 0 ? QString::number(hits * 100 / (hits + misses), 'f', 1) + "%" : "—");
        metrics_[4]->setText(QString("%1 / %2 KiB/s").arg(totals.value("instantaneous_input_kbps"), 0, 'f', 2)
                                                    .arg(totals.value("instantaneous_output_kbps"), 0, 'f', 2));
    }

    void complete(const QueryResult &result) {
        const auto operation = std::exchange(activeOp_, std::nullopt);
        const auto path = std::exchange(exportPath_, {});
        if (operation == Op::Info) updateMetrics(result);
        QString status = result.cancelled ? "已停止" : result.error;
        if (status.isEmpty() && !path.isEmpty()) status = writeBackup(path, result);
        if (status.isEmpty() && operation == Op::Restore)
            status = QString("已恢复 %1 / %2 个键。详情见结果表。").arg(result.affectedRows).arg(result.rows.size());
        if (status.isEmpty() && operation == Op::Analyze) {
            status = QString("检查 %1 个键，返回 %2 行%3").arg(result.affectedRows).arg(result.rows.size())
                         .arg(result.truncated ? " · 已达到采样预算" : "");
            QMap<QString, qint64> sizeByType;
            for (const auto &row : result.rows)
                sizeByType[row.at(3).toString()] += row.at(1).toLongLong();
            QStringList totals;
            for (auto it = sizeByType.cbegin(); it != sizeByType.cend() && totals.size() < 10; ++it)
                totals << QString("%1 %2 KiB").arg(it.key()).arg(it.value() / 1024.0, 0, 'f', 1);
            if (!totals.isEmpty()) status += "\n采样内存（估算） · " + totals.join(" · ");
        }
        if (status.isEmpty())
            status = QString("%1 行 · %2 ms%3").arg(result.rows.size()).arg(result.elapsedMs)
                         .arg(result.truncated ? " · 结果已截断" : "");
        model_->setResult(result);
        setBusy(false, status);
        if (!result.error.isEmpty()) live_->setChecked(false);
    }

    void exportBackup(bool csv) {
        if (busy_ || (!wholeDatabase_ && (keys_.isEmpty() || keys_.size()>keyLimit))) return;
        live_->setChecked(false);
        const auto extension = csv ? QStringLiteral(".csv") : QStringLiteral(".json");
        auto path = QFileDialog::getSaveFileName(this, "导出 Redis 数据", "redis-backup" + extension,
                                                 csv ? "CSV (*.csv)" : "JSON (*.json)");
        if (path.isEmpty()) return;
        if (!path.endsWith(extension, Qt::CaseInsensitive)) path += extension;
        RedisOperationRequest request;
        request.operation = Op::Snapshot;
        if (wholeDatabase_) request.number=1;
        else request.keys = keys_;
        if (run(request)) {
            exportPath_ = path;
            exportCsv_ = csv;
        }
    }

    QString writeBackup(const QString &path, const QueryResult &result) const {
        if (result.truncated || result.cellTruncated || (!wholeDatabase_ && result.redisSnapshots.isEmpty()))
            return "导出未写入。请缩小范围，并确认键仍然存在。";
        QByteArray bytes;
        if (exportCsv_) {
            bytes = "key_base64,dump_base64,expires_at_ms\r\n";
            for (const auto &entry : result.redisSnapshots) {
                bytes += entry.key.toBase64() + ',' + entry.dump.toBase64() + ',' +
                         QByteArray::number(entry.expiresAtMs) + "\r\n";
            }
        } else {
            QJsonArray entries;
            for (const auto &entry : result.redisSnapshots) entries.append(backupEntry(entry));
            bytes = QJsonDocument(QJsonObject{{"format", "quesail-redis-backup"}, {"version", 1}, {"entries", entries}})
                        .toJson(QJsonDocument::Compact);
        }
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
            return "无法保存导出文件";
        return QString("已导出 %1 个键，%2 个已消失。").arg(result.redisSnapshots.size())
                   .arg((wholeDatabase_ ? result.rows.size() : keys_.size()) - result.redisSnapshots.size());
    }

    void importBackup() {
        if (busy_ || readOnly_) return;
        live_->setChecked(false);
        const auto path = QFileDialog::getOpenFileName(this, "导入 Redis 备份", {}, "Quesail Redis JSON (*.json)");
        if (path.isEmpty()) return;
        QFile file(path);
        auto entries = readBackup(file);
        if (entries.isEmpty()) {
            status_->setText("备份格式无效、无可用键或超出导入预算");
            return;
        }
        confirmRestore(std::move(entries));
    }

    void confirmRestore(QVector<RedisKeySnapshot> entries) {
        ui::Dialog review(this);
        review.setWindowTitle("预览 Redis 导入");
        auto *layout = new QVBoxLayout(&review);
        layout->addWidget(label(QString("%1 · %2 条记录\n将跳过已有键和已到期的记录。").arg(target()).arg(entries.size())));
        auto *view = new QTableView(&review);
        auto *preview = new ResultModel(view);
        QueryResult result;
        result.columns = QStringList{"键（Base64）", "序列化字节", "绝对过期时间（毫秒）"};
        for (const auto &entry : entries)
            result.rows.append({QString::fromLatin1(entry.key.toBase64()), qlonglong(entry.dump.size()),
                                entry.expiresAtMs < 0 ? QString("永久") : QString::number(entry.expiresAtMs)});
        preview->setResult(std::move(result));
        view->setModel(preview);
        view->horizontalHeader()->setStretchLastSection(true);
        layout->addWidget(view);
        auto *actions = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Cancel);
        actions->button(QDialogButtonBox::Apply)->setText("恢复到目标");
        actions->button(QDialogButtonBox::Cancel)->setText("取消");
        connect(actions->button(QDialogButtonBox::Apply), &QPushButton::clicked, &review, &QDialog::accept);
        connect(actions, &QDialogButtonBox::rejected, &review, &QDialog::reject);
        layout->addWidget(actions);
        if (review.exec() != QDialog::Accepted) return;
        RedisOperationRequest request;
        request.operation = Op::Restore;
        request.entries = std::move(entries);
        run(std::move(request));
    }

    void inspectRdb(bool restore) {
        if (busy_ || (restore && readOnly_)) return;
        live_->setChecked(false);
        const auto executable = redisExecutable("redis-check-rdb");
        if (executable.isEmpty()) { status_->setText("未找到 redis-check-rdb"); return; }
        const auto path = QFileDialog::getOpenFileName(this, "分析 Redis RDB", {}, "Redis RDB (*.rdb);;所有文件 (*)");
        if (path.isEmpty()) return;
        const QFileInfo info(path);
        const qint64 fileLimit = restore ? backupLimit : 256 * 1024 * 1024;
        if (!info.isFile() || info.size() > fileLimit) {
            status_->setText(QString("请选择不超过 %1 MiB 的 RDB 文件").arg(fileLimit / 1024 / 1024));
            return;
        }
        checker_.setProcessChannelMode(QProcess::MergedChannels);
        checkOutput_.clear();
        const int sequence = ++checkSequence_;
        disconnect(&checker_, nullptr, this, nullptr);
        connect(&checker_, &QProcess::readyRead, this, [this] {
            const auto output = checker_.readAll();
            checkOutput_.append(output.left(qMax<qsizetype>(0, 65536 - checkOutput_.size())));
        });
        connect(&checker_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) setBusy(false, "无法启动 redis-check-rdb");
        });
        connect(&checker_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [this, restore, path = info.absoluteFilePath()](int code, QProcess::ExitStatus state) {
            QueryResult result;
            result.columns = QStringList{"RDB 检查输出"};
            for (const auto &line : QString::fromUtf8(checkOutput_).split('\n', Qt::SkipEmptyParts))
                result.rows.append({line.left(2048)});
            model_->setResult(std::move(result));
            const bool valid = state == QProcess::NormalExit && code == 0;
            if (valid && restore) {
                static const QRegularExpression keys(R"(\] (\d+) keys read)");
                const auto count = keys.match(QString::fromUtf8(checkOutput_));
                if (!count.hasMatch() || count.captured(1).toLongLong() > keyLimit) {
                    setBusy(false, "RDB 键数量无效或超过 200 个");
                    return;
                }
                loadRdb(path);
            } else
                setBusy(false, valid ? "RDB 完整性检查通过" : "RDB 检查失败或已停止");
        });
        setBusy(true, "正在离线分析…");
        checker_.start(executable, {info.absoluteFilePath()});
        QTimer::singleShot(15000, this, [this, sequence] {
            if (checkSequence_ == sequence && checker_.state() != QProcess::NotRunning) checker_.kill();
        });
    }

    void loadRdb(const QString &path) {
        const auto redisServer = redisExecutable("redis-server");
        if (redisServer.isEmpty()) { setBusy(false, "RDB 恢复需要本机 redis-server"); return; }

        auto directory = std::make_unique<QTemporaryDir>();
        QTcpServer reservation;
        if (!directory->isValid() || !reservation.listen(QHostAddress::LocalHost, 0)) {
            setBusy(false, "无法创建本地 RDB 临时工作区");
            return;
        }
        QFile source(path);
        QSaveFile staged(directory->filePath("dump.rdb"));
        if (!source.open(QIODevice::ReadOnly) || source.size() > backupLimit ||
            !staged.open(QIODevice::WriteOnly)) {
            setBusy(false, "无法暂存 RDB 文件");
            return;
        }
        const auto bytes = source.read(backupLimit + 1);
        if (bytes.isEmpty() || bytes.size() > backupLimit || !source.atEnd() ||
            staged.write(bytes) != bytes.size() || !staged.commit()) {
            setBusy(false, "无法暂存 RDB 文件");
            return;
        }
        const auto port = reservation.serverPort();
        const auto password = QUuid::createUuid().toString(QUuid::Id128);
        QByteArray conf = "bind 127.0.0.1\nprotected-mode yes\nport " + QByteArray::number(port);
        conf += "\nrequirepass " + password.toLatin1();
        conf += "\ndbfilename dump.rdb\ndatabases 1\nsave \"\"\nappendonly no\ndaemonize no\n";
        QFile config(directory->filePath("redis.conf"));
        if (!config.open(QIODevice::WriteOnly) || !config.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
            config.write(conf) != conf.size() || !config.flush()) {
            setBusy(false, "无法写入本地 RDB 临时配置");
            return;
        }
        config.close();
        reservation.close();
        scratchDir_ = std::move(directory);
        scratchSession_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
        scratch_.setWorkingDirectory(scratchDir_->path());
        scratch_.setProcessChannelMode(QProcess::MergedChannels);
        scratchOutput_.clear();
        scratchSubmitted_ = false;
        ConnectionProfile scratchProfile;
        scratchProfile.id = scratchSession_;
        scratchProfile.driver = DatabaseKind::Redis;
        scratchProfile.tls = false;
        scratchProfile.host = "127.0.0.1";
        scratchProfile.port = port;
        scratchProfile.database = "0";
        scratchProfile.password = password;
        scratchProfile.credentialSource = CredentialSource::Prompt;
        scratchProfile.readOnly = true;
        scratchProfile.advanced.connectTimeout = 2;
        scratchProfile.advanced.readTimeout = 2;
        connect(&scratch_, &QProcess::readyRead, this, [this, scratchProfile] {
            const auto bytes = scratch_.readAll();
            if (scratchSubmitted_ || !scratchDir_) return;
            scratchOutput_ += bytes;
            if (scratchOutput_.size() > 65536) {
                disposeScratch();
                setBusy(false, "本地 Redis 装载 RDB 的日志超过上限");
                return;
            }
            if (!scratchOutput_.contains("Ready to accept connections")) return;
            scratchSubmitted_ = true;
            QueryExecutionOptions options;
            options.sessionId = scratchSession_;
            RedisOperationRequest snapshot;
            snapshot.operation = Op::Snapshot;
            snapshot.number = 1;
            options.redisOperation = snapshot;
            if (!service_ || !service_->run(scratchProfile, {}, QueryLimits{keyLimit}, options)) {
                disposeScratch();
                setBusy(false, "无法启动 RDB 中键的预检");
            }
        });
        connect(&scratch_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error != QProcess::FailedToStart || !scratchDir_) return;
            disposeScratch();
            setBusy(false, "无法启动本地 Redis 临时实例");
        });
        connect(&scratch_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [this] {
            if (!scratchDir_) return;
            disposeScratch();
            setBusy(false, "本地 Redis 无法装载 RDB。请确认文件只包含 db0 且格式受本机 Redis 支持。");
        });
        setBusy(true, "正在隔离的本地 Redis 中读取 RDB…");
        scratch_.start(redisServer, {config.fileName()});
        const auto id = scratchSession_;
        QTimer::singleShot(15000, this, [this, id] {
            if (scratchSession_ != id) return;
            disposeScratch();
            setBusy(false, "RDB 预检超时");
        });
    }

    void finishRdbLoad(const QueryResult &result) {
        disposeScratch();
        if (!result.error.isEmpty() || result.cancelled || result.truncated || result.redisSnapshots.isEmpty()) {
            setBusy(false, result.error.isEmpty() ? "没有在预算内找到可恢复的 RDB 键" : result.error);
            return;
        }
        setBusy(false, "RDB 已读取，请核对要恢复的键");
        confirmRestore(result.redisSnapshots);
    }

    void disposeScratch() {
        if (!scratchDir_) return;
        const auto id = std::exchange(scratchSession_, {});
        if (service_) service_->disconnectSession(id, "0", id);
        disconnect(&scratch_, nullptr, this, nullptr);
        if (scratch_.state() != QProcess::NotRunning) {
            scratch_.kill();
            scratch_.waitForFinished(100);
        }
        scratchDir_.reset();
    }

    QPointer<QueryService> service_;
    const QString profileId_, title_, database_;
    const bool readOnly_;
    const QVector<QByteArray> keys_;
    const std::function<std::optional<ConnectionProfile>()> resolve_;
    const QString session_;
    QTabWidget *tabs_;
    QLabel *status_, *transferScope_;
    ResultModel *model_;
    QVector<QLabel *> metrics_;
    Button *stop_, *exportJson_, *exportCsvButton_;
    ui::CheckBox *live_;
    ui::TextInput *pattern_;
    QTimer refresh_;
    QProcess checker_, scratch_;
    std::unique_ptr<QTemporaryDir> scratchDir_;
    QString scratchSession_;
    QByteArray scratchOutput_;
    bool scratchSubmitted_ = false;
    QByteArray checkOutput_;
    int checkSequence_ = 0;
    std::optional<Op> activeOp_;
    QString exportPath_;
    bool exportCsv_ = false, busy_ = false, wholeDatabase_ = false;
};
}

void openRedisTools(QWidget *parent, quesail::QueryService &service, const QString &profileId, const QString &title,
                    const QString &database, bool readOnly, QVector<QByteArray> keys,
                    std::function<std::optional<quesail::ConnectionProfile>()> resolve, RedisToolsPage page) {
    if (auto *existing = dynamic_cast<RedisToolsDialog*>(parent->findChild<QDialog *>("redisTools", Qt::FindDirectChildrenOnly))) {
        existing->show();
        existing->raise();
        existing->activateWindow();
        existing->openPage(page);
        return;
    }
    auto *dialog = new RedisToolsDialog(parent, service, profileId, title, database, readOnly, std::move(keys),
                                      std::move(resolve));
    dialog->show();
    dialog->openPage(page);
}
