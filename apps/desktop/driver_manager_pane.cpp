#include "main_window.hpp"
#include "workspace_pane.hpp"
#include "components.hpp"
#include "connection_form.hpp"
#include "java_launch_dialog.hpp"
#include "quesail/database.hpp"
#include "quesail/http_services.hpp"
#include "quesail/driver_packages.hpp"
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QLocale>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QProgressBar>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStyledItemDelegate>
#include <QStyleOptionViewItem>
#include <QTemporaryDir>
#include <QTabWidget>
#include <QThreadPool>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <atomic>
#include <optional>
#include <utility>

namespace {
using quesail::DriverDownload;
using quesail::DriverPackage;
using quesail::DatabaseKind;
using quesail::JavaRuntimePreference;
using quesail::JavaRuntimeSource;


using namespace quesail::ui;

enum class Page { Catalog, Jdbc, Storage };
enum class Family { All, Relational, Domestic, Embedded, Analytics, Document, Messaging };
enum class State { All, Available, Setup, Unavailable };

constexpr std::pair<DatabaseKind, DriverPackage> jdbcPackages[] = {
    {DatabaseKind::H2, DriverPackage::H2},
    {DatabaseKind::Access, DriverPackage::Access},
    {DatabaseKind::Ignite2, DriverPackage::Ignite2},
    {DatabaseKind::Neo4j, DriverPackage::Neo4j},
    {DatabaseKind::Iris, DriverPackage::Iris},
    {DatabaseKind::Spanner, DriverPackage::Spanner},
    {DatabaseKind::SpannerPostgres, DriverPackage::Spanner},
    {DatabaseKind::Hive, DriverPackage::Hive},
    {DatabaseKind::SparkSql, DriverPackage::Hive},
    {DatabaseKind::Trino, DriverPackage::Trino},
    {DatabaseKind::PrestoSql, DriverPackage::PrestoSql},
    {DatabaseKind::Dameng, DriverPackage::Dameng},
    {DatabaseKind::Db2, DriverPackage::Db2},
    {DatabaseKind::Kingbase, DriverPackage::Kingbase},
    {DatabaseKind::GaussDb, DriverPackage::GaussDb},
    {DatabaseKind::OpenGauss, DriverPackage::OpenGauss},
};

Family driverFamily(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::Rqlite:
    case DatabaseKind::SQLite:
    case DatabaseKind::H2:
    case DatabaseKind::Access:
    case DatabaseKind::DuckDb:
        return Family::Embedded;
    case DatabaseKind::BigQuery:
    case DatabaseKind::Spanner:
    case DatabaseKind::SpannerPostgres:
    case DatabaseKind::Databend:
    case DatabaseKind::CnosDb:
    case DatabaseKind::IoTDb:
    case DatabaseKind::Tdengine:
    case DatabaseKind::Hive:
    case DatabaseKind::SparkSql:
    case DatabaseKind::Ignite3:
    case DatabaseKind::Ignite2:
    case DatabaseKind::Trino:
    case DatabaseKind::PrestoSql:
    case DatabaseKind::ClickHouse:
    case DatabaseKind::Doris:
    case DatabaseKind::StarRocks:
        return Family::Analytics;
    case DatabaseKind::RabbitMq:
    case DatabaseKind::Pulsar:
    case DatabaseKind::Artemis:
    case DatabaseKind::Sqs:
    case DatabaseKind::ServiceBus:
    case DatabaseKind::PubSub:
    case DatabaseKind::Nats:
    case DatabaseKind::Mqtt:
    case DatabaseKind::Kafka:
    case DatabaseKind::RocketMq:
        return Family::Messaging;
    case DatabaseKind::ZooKeeper:
    case DatabaseKind::Etcd:
    case DatabaseKind::EtcdV2:
    case DatabaseKind::Valkey:
    case DatabaseKind::Redis:
    case DatabaseKind::Qdrant:
    case DatabaseKind::Weaviate:
    case DatabaseKind::ChromaDb:
    case DatabaseKind::CouchDb:
    case DatabaseKind::Meilisearch:
    case DatabaseKind::Neo4j:
    case DatabaseKind::NebulaGraph:
    case DatabaseKind::ScyllaDb:
    case DatabaseKind::DocumentDb:
    case DatabaseKind::Cassandra:
    case DatabaseKind::MongoDb:
        return Family::Document;
    case DatabaseKind::Dameng:
    case DatabaseKind::Kingbase:
    case DatabaseKind::UxDb:
    case DatabaseKind::OceanBase:
    case DatabaseKind::OceanBaseOracle:
    case DatabaseKind::GaussDb:
    case DatabaseKind::OpenGauss:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::PolarDbPostgres:
    case DatabaseKind::TiDB:
        return Family::Domestic;
    default:
        return Family::Relational;
    }
}

QString stateLabel(State state) {
    switch (state) {
    case State::Available: return "可用";
    case State::Setup: return "待配置";
    case State::Unavailable: return "当前构建不可用";
    default: return {};
    }
}

struct DriverEntry {
    quesail::DriverInfo info;
    QString transport;
    QString version;
    QString artifact;
    QString localJar;
    std::optional<DriverPackage> package;
    QUrl vendorUrl;
    State state = State::Unavailable;
    bool installed = false;
};

QLabel* label(QWidget* parent, const QString& text = {}, const QString& role = {}) {
    auto* value = new QLabel(text, parent);
    value->setTextFormat(Qt::PlainText);
    value->setObjectName(role);
    return value;
}

QVector<DriverEntry> driverEntries() {
    QVector<DriverEntry> entries;
    for (const auto& info : quesail::driverRegistry()) {
        DriverEntry entry;
        entry.info = info;
        entry.state = info.ready ? State::Available : State::Unavailable;
        const bool jdbc = quesail::usesJdbcDriver(info.id);
        entry.transport = jdbc ? "JDBC" : "原生";
        if (jdbc) {
            entry.localJar = quesail::managedJdbcJar(info.id);
            entry.installed = !entry.localJar.isEmpty();
            if (quesail::jdbcBridgeSupported()) {
                entry.state = info.ready && entry.installed ? State::Available : State::Setup;
                for (const auto& [kind, package] : jdbcPackages)
                    if (kind == info.id) entry.package = package;
                if (info.ready && !entry.installed)
                    entry.info.status = info.id == DatabaseKind::UxDb
                        ? "在连接的高级设置中选择优炫官方 JAR。"
                        : "可安装托管 JAR，也可以在连接的高级设置中选择厂商 JAR。";
            }
        }
        if (const auto service=quesail::httpServiceInfo(info.id)) {
            entry.transport = "HTTP(S)";
            entry.vendorUrl = QUrl(QString::fromLatin1(service->documentation));
        }
        switch (info.id) {
        case DatabaseKind::Mqtt:
            entry.transport = "MQTT";
            entry.vendorUrl = QUrl("https://mqtt.org/mqtt-specification/");
            break;
        case DatabaseKind::ZooKeeper:
            entry.transport = "ZooKeeper";
            entry.vendorUrl = QUrl("https://zookeeper.apache.org/doc/current/zookeeperProgrammers.html");
            break;
        case DatabaseKind::RocketMq:
            entry.transport = "RocketMQ Remoting";
            entry.vendorUrl = QUrl("https://rocketmq.apache.org/docs/cli-admin-tool/");
            break;
        case DatabaseKind::Kafka:
            entry.transport = "Kafka";
            entry.vendorUrl = QUrl("https://kafka.apache.org/");
            break;
        case DatabaseKind::Ignite3:
            entry.transport = "Ignite Thin";
            entry.vendorUrl = QUrl("https://ignite.apache.org/download/");
            break;
        case DatabaseKind::Tdengine:
            entry.transport = "WebSocket";
            entry.vendorUrl = QUrl("https://tdengine.com/downloads/");
            if (info.ready) entry.state = State::Setup;
            break;
        case DatabaseKind::CnosDb:
            entry.transport = "HTTP(S)";
            entry.vendorUrl = QUrl("https://docs.cnosdb.com/en/docs/reference/rest_api/");
            break;
        case DatabaseKind::Databend:
            entry.transport = "HTTP(S)";
            entry.vendorUrl = QUrl("https://docs.databend.com/developer/apis/http");
            break;
        case DatabaseKind::Trino:
            entry.vendorUrl = QUrl("https://trino.io/docs/current/client/jdbc.html");
            break;
        case DatabaseKind::PrestoSql:
            entry.vendorUrl = QUrl("https://trino.io/blog/2021/01/04/migrating-from-prestosql-to-trino");
            break;
        case DatabaseKind::Etcd:
        case DatabaseKind::EtcdV2:
            entry.transport = "HTTP(S)";
            entry.vendorUrl = QUrl(info.id == DatabaseKind::Etcd ?
                "https://etcd.io/docs/v3.6/dev-guide/api_grpc_gateway/" : "https://etcd.io/docs/v2.3/api/");
            break;
        case DatabaseKind::RabbitMq:
            entry.transport = "HTTP(S)";
            entry.vendorUrl = QUrl("https://www.rabbitmq.com/docs/http-api-reference");
            break;
        case DatabaseKind::Firebird:
            entry.vendorUrl = QUrl("https://www.firebirdsql.org/en/server-packages/");
            break;
        case DatabaseKind::Oracle:
            entry.transport = "OCI";
            entry.vendorUrl = QUrl("https://www.oracle.com/database/technologies/instant-client/downloads.html");
            if (info.ready) entry.state = State::Setup;
            break;
        case DatabaseKind::SQLServer:
            entry.transport = "ODBC";
            entry.vendorUrl = QUrl("https://learn.microsoft.com/sql/connect/odbc/download-odbc-driver-for-sql-server");
            if (!info.ready && info.status.startsWith("未安装")) entry.state = State::Setup;
            break;
        case DatabaseKind::Rqlite:
        case DatabaseKind::Qdrant:
        case DatabaseKind::Weaviate:
        case DatabaseKind::ChromaDb:
        case DatabaseKind::CouchDb:
        case DatabaseKind::Meilisearch:
            entry.transport = "HTTP(S)";
            entry.vendorUrl = QUrl(QString::fromLatin1(quesail::httpServiceInfo(info.id)->documentation));
            break;
        case DatabaseKind::NebulaGraph:
            entry.transport = "nGQL";
            entry.vendorUrl = QUrl("https://docs.nebula-graph.io/3.8.0/");
            break;
        case DatabaseKind::BigQuery:
            entry.transport = "HTTP(S)";
            entry.vendorUrl = QUrl("https://cloud.google.com/bigquery/docs/reference/rest/v2/jobs");
            break;
        case DatabaseKind::Spanner:
        case DatabaseKind::SpannerPostgres:
            entry.vendorUrl = QUrl("https://docs.cloud.google.com/spanner/docs/use-oss-jdbc");
            break;
        case DatabaseKind::Iris:
            entry.vendorUrl = QUrl("https://docs.intersystems.com/components/csp/docbook/DocBook.UI.Page.cls?KEY=GDRIVE_iris");
            break;
        case DatabaseKind::Cache:
            entry.vendorUrl = QUrl("https://docs.intersystems.com/latest/csp/docbook/DocBook.UI.Page.cls?KEY=BGJD_connecting");
            if (info.ready) entry.info.status = "请在连接的高级设置中选择与服务版本匹配的 cachejdbc.jar";
            break;
        case DatabaseKind::UxDb:
            entry.vendorUrl = QUrl("https://license.uxsino.com/download");
            break;
        case DatabaseKind::Valkey:
        case DatabaseKind::Redis:
            if (quesail::managedRedisSupported()) {
                entry.package = DriverPackage::Redis;
                const auto dir = quesail::driverPackageDirectory(DriverPackage::Redis);
                entry.installed = !dir.isEmpty() &&
                    QFileInfo(QDir(dir).filePath(quesail::redisPackageLibraryName())).isFile();
                if (!info.ready) entry.state = State::Setup;
            }
            break;
        default:
            break;
        }
        if (entry.package) {
            const auto spec = quesail::driverDownload(*entry.package);
            entry.artifact = spec.asset;
            if (spec.asset.isEmpty()) entry.package.reset();
            // Managed JDBC asset names end in the actual artifact version.
            if (jdbc) entry.version = spec.url.path().section('/', -2, -2);
        }
        entries.push_back(std::move(entry));
    }
    std::stable_sort(entries.begin(), entries.end(), [](const auto& left, const auto& right) {
        return left.info.name.compare(right.info.name, Qt::CaseInsensitive) < 0;
    });
    return entries;
}

class CurrentDriverRowDelegate final : public EnlargedItemIconDelegate {
public:
    explicit CurrentDriverRowDelegate(QTableView& view) : EnlargedItemIconDelegate(&view), view_(view) {}

protected:
    void initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const override {
        QStyledItemDelegate::initStyleOption(option, index);
        if (index.row() == view_.currentIndex().row()) option->state |= QStyle::State_Selected;
    }

private:
    const QTableView& view_;
};

class DriverManagerPane final : public WorkspacePane {
    QNetworkAccessManager network_;
    QNetworkReply* reply_ = nullptr;
    QProcess extract_;
    std::unique_ptr<QTemporaryDir> stage_;
    std::unique_ptr<QSaveFile> downloadFile_;
    QCryptographicHash hash_{QCryptographicHash::Sha256};
    DriverPackage package_ = DriverPackage::Java;
    std::optional<DriverPackage> jdbcAfterJava_;
    DriverDownload download_;
    CategoryList* navigation_ = nullptr;
    QStackedWidget* pages_ = nullptr;
    QWidget* catalog_ = nullptr;
    QWidget* storage_ = nullptr;
    QFrame* javaPanel_ = nullptr;
    QLabel* heading_ = nullptr;
    Select* javaSource_ = nullptr;
    QWidget* javaPathRow_ = nullptr;
    TextInput* javaPath_ = nullptr;
    QLabel* javaStatus_ = nullptr;
    PushButton* javaSave_ = nullptr;
    PushButton* javaInstall_ = nullptr;
    PushButton* javaLaunch_ = nullptr;
    QLabel* javaLaunchStatus_ = nullptr;
    TextInput* search_ = nullptr;
    Select* family_ = nullptr;
    Select* filter_ = nullptr;
    QLabel* matchCount_ = nullptr;
    ObjectGrid* grid_ = nullptr;
    QStandardItemModel* model_ = nullptr;
    QStackedWidget* results_ = nullptr;
    QFrame* details_ = nullptr;
    QLabel* detailName_ = nullptr;
    QLabel* detailText_ = nullptr;
    PushButton* action_ = nullptr;
    PushButton* localJar_ = nullptr;
    PushButton* refresh_ = nullptr;
    PushButton* returnToConnection_ = nullptr;
    QLabel* status_ = nullptr;
    QProgressBar* progress_ = nullptr;
    std::array<QLabel*, 5> usage_{};
    QThreadPool storageScan_;
    std::atomic_bool closing_{false};
    bool scanning_ = false;
    bool installing_ = false;
    QVector<DriverEntry> entries_;
    std::function<void(QString)> resumeConnection_;
    qint64 downloaded_ = 0;
    DatabaseKind selected_ = DatabaseKind::Unknown;

    QString assetPath() const { return stage_->filePath("download.tar.gz"); }

    void reset(const QString& message) {
        stage_.reset();
        downloadFile_.reset();
        jdbcAfterJava_.reset();
        progress_->hide();
        installing_ = false;
        returnToConnection_->setEnabled(true);
        status_->setText(message);
        refreshCatalog();
        if (navigation_->currentRow() == int(Page::Storage)) scanStorage();
    }

    QNetworkReply* request(const QUrl& url) {
        QNetworkRequest request(url);
        request.setRawHeader("User-Agent", "Quesail-DriverManager");
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        request.setTransferTimeout(30000);
        reply_ = network_.get(request);
        reply_->setReadBufferSize(128 * 1024);
        return reply_;
    }

    void readRelease() {
        const QUrl url(QStringLiteral("https://api.github.com/repos/duhbbx/Quesail/releases/tags/v" QUESAIL_VERSION));
        auto* reply = request(url);
        auto metadata = std::make_shared<QByteArray>();
        connect(reply, &QIODevice::readyRead, this, [reply, metadata] {
            metadata->append(reply->readAll());
            if (metadata->size() > 1024 * 1024) reply->abort();
        });
        connect(reply, &QNetworkReply::finished, this, [this, reply, metadata] {
            metadata->append(reply->readAll());
            reply_ = nullptr;
            reply->deleteLater();
            if (reply->error() != QNetworkReply::NoError) {
                const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                if (status == 404) {
                    reset(package_ == DriverPackage::Redis
                        ? "此版本没有对应的 Redis 驱动发布。请使用包含原生组件的安装包。"
                        : "此版本的托管 Java 组件尚未发布。可以使用系统 Java 或自定义路径。");
                } else if (status == 429 || (status == 403 && reply->rawHeader("X-RateLimit-Remaining") == "0")) {
                    reset("GitHub 暂时限制了组件下载请求。请稍后再试。");
                } else {
                    reset("无法读取此版本的 GitHub Release。请检查网络后重试。");
                }
                return;
            }
            auto asset = quesail::githubDriverAsset(download_, *metadata);
            if (asset.url.isEmpty()) {
                reset("此版本尚未发布与当前平台匹配的组件。");
                return;
            }
            download_ = std::move(asset);
            startDownload();
        });
    }

    void startDownload() {
        const auto target = quesail::driverPackageDirectory(package_);
        if (target.isEmpty()) { reset("无法定位组件目录"); return; }
        if (!QDir().mkpath(QFileInfo(target).absolutePath())) { reset("无法创建组件目录"); return; }
        if (download_.archive) {
            stage_ = std::make_unique<QTemporaryDir>(QFileInfo(target).absolutePath() + "/.install-XXXXXX");
            if (!stage_->isValid()) { reset("无法创建临时组件目录"); return; }
        } else if (!QDir().mkpath(target)) { reset("无法创建 JDBC 驱动目录"); return; }
        const auto file = download_.archive ? assetPath() : QDir(target).filePath(download_.asset);
        downloadFile_ = std::make_unique<QSaveFile>(file);
        if (!downloadFile_->open(QIODevice::WriteOnly)) { reset("无法写入组件文件"); return; }
        hash_.reset();
        downloaded_ = 0;
        status_->setText("正在下载 " + download_.asset);
        auto* reply = request(download_.url);
        const auto consume = [this, reply] {
            const auto bytes = reply->readAll();
            downloaded_ += bytes.size();
            if (downloaded_ > download_.maxBytes ||
                downloadFile_->write(bytes) != bytes.size()) { reply->abort(); return; }
            hash_.addData(bytes);
        };
        connect(reply, &QIODevice::readyRead, this, consume);
        connect(reply, &QNetworkReply::downloadProgress, this, [this](qint64 received, qint64 total) {
            if (total > 0 && total <= download_.maxBytes) {
                progress_->setRange(0, 100);
                progress_->setValue(int(received * 100 / total));
            }
        });
        connect(reply, &QNetworkReply::finished, this, [this, reply, consume] {
            // A network error or an abort may complete synchronously during a read.
            if (reply->error() == QNetworkReply::NoError && reply->bytesAvailable() > 0) consume();
            reply_ = nullptr;
            reply->deleteLater();
            if (reply->error() != QNetworkReply::NoError || downloaded_ > download_.maxBytes ||
                hash_.result() != download_.sha256) {
                reset("组件下载未完成，或 SHA-256 校验失败。");
                return;
            }
            if (!downloadFile_->commit()) { reset("无法保存已校验的组件"); return; }
            downloadFile_.reset();
            if (download_.archive) unpack();
            else reset("JDBC 驱动已安装，可以返回连接窗口测试。");
        });
    }

    void unpack() {
        const auto payload = stage_->filePath("payload");
        if (!QDir().mkdir(payload)) { reset("无法创建组件解压目录"); return; }
#ifdef Q_OS_WIN
        const auto tar = QStandardPaths::findExecutable("tar.exe", {qEnvironmentVariable("SystemRoot") + "/System32"});
#else
        const auto tar = QStandardPaths::findExecutable("tar", {"/usr/bin", "/bin"});
#endif
        if (tar.isEmpty()) { reset("系统缺少 tar，无法解压组件"); return; }
        status_->setText("下载校验通过，正在解压");
        progress_->setRange(0, 0);
        extract_.start(tar, {"-xzf", assetPath(), "--no-same-owner", "-C", payload});
    }

    void install(DriverPackage package) {
        if (installing_) return;
        const bool jdbcPackage = package != DriverPackage::Java && package != DriverPackage::Redis;
        const auto java = quesail::javaRuntimePreference().value_or(JavaRuntimePreference{});
        if (jdbcPackage && java.source == JavaRuntimeSource::Managed &&
            std::none_of(entries_.cbegin(), entries_.cend(), [](const auto& entry) {
                return quesail::usesJdbcDriver(entry.info.id) && entry.info.ready;
            }) && !quesail::driverDownload(DriverPackage::Java).asset.isEmpty()) {
            jdbcAfterJava_ = package;
            package = DriverPackage::Java;
        }
        package_ = package;
        download_ = quesail::driverDownload(package);
        if (download_.asset.isEmpty()) return;
        installing_ = true;
        returnToConnection_->setEnabled(false);
        updateDetails();
        updateJava();
        status_->setText("正在读取组件信息…");
        progress_->setRange(0, 0);
        progress_->show();
        if (download_.archive) readRelease();
        else startDownload();
    }

    Page page() const { return static_cast<Page>(navigation_->currentRow()); }

    DatabaseKind currentKind() const {
        const auto cell = model_->index(grid_->currentIndex().row(), 0);
        return cell.isValid() ? static_cast<DatabaseKind>(cell.data(Qt::UserRole).toInt())
                              : DatabaseKind::Unknown;
    }

    const DriverEntry* currentEntry() const {
        const auto kind = currentKind();
        const auto found = std::find_if(entries_.cbegin(), entries_.cend(),
                                       [kind](const auto& entry) { return entry.info.id == kind; });
        return found == entries_.cend() ? nullptr : &*found;
    }

    void updateDetails() {
        const auto* entry = currentEntry();
        details_->setVisible(entry != nullptr);
        if (!entry) return;
        detailName_->setText(entry->info.name);
        auto description = entry->info.provider + "\n" + entry->info.status;
        if (!entry->artifact.isEmpty()) {
            description += "\n" + entry->artifact;
            if (!entry->localJar.isEmpty())
                description += "  ·  " + QLocale().formattedDataSize(QFileInfo(entry->localJar).size());
        }
        detailText_->setText(description);
        detailText_->setToolTip(entry->localJar);
        const bool installable = entry->package && !entry->installed;
        const bool vendor = !entry->vendorUrl.isEmpty();
        action_->setVisible(installable || vendor);
        if (installable) action_->setText("下载安装");
        else if (vendor) action_->setText("打开厂商下载页");
        action_->setEnabled(!installing_);
        const bool canChoose = selected_ == entry->info.id && quesail::usesJdbcDriver(selected_) &&
                               quesail::jdbcBridgeSupported();
        localJar_->setVisible(canChoose);
        localJar_->setEnabled(!installing_);
    }

    void filterCatalog(DatabaseKind preferred) {
        const auto query = search_->text().trimmed();
        const auto family = static_cast<Family>(family_->currentData().toInt());
        const auto filter = static_cast<State>(filter_->currentData().toInt());
        const bool jdbcOnly = page() == Page::Jdbc;
        model_->removeRows(0, model_->rowCount());
        int selectedRow = -1;
        for (const auto& entry : entries_) {
            if (jdbcOnly && !quesail::usesJdbcDriver(entry.info.id)) continue;
            if (!jdbcOnly && family != Family::All && driverFamily(entry.info.id) != family) continue;
            if (filter != State::All && entry.state != filter) continue;
            const QStringList terms{entry.info.name, quesail::databaseKindKey(entry.info.id),
                                    entry.transport, entry.info.provider, entry.version, entry.artifact,
                                    entry.localJar};
            if (!terms.join(' ').contains(query, Qt::CaseInsensitive)) continue;
            if (entry.info.id == preferred) selectedRow = model_->rowCount();

            const QStringList values{entry.info.name, entry.transport, stateLabel(entry.state),
                                     entry.version.isEmpty() ? QString("—") : entry.version};
            QList<QStandardItem*> cells;
            for (const auto& value : values) {
                auto* cell = new QStandardItem(value);
                cell->setToolTip(entry.info.provider + "\n" + entry.info.status);
                cells.append(cell);
            }
            cells.front()->setIcon(databaseIcon(entry.info.id));
            cells.front()->setData(static_cast<int>(entry.info.id), Qt::UserRole);
            if (entry.state == State::Available) cells[2]->setForeground(QColor("#24624f"));
            if (entry.state == State::Setup) cells[2]->setForeground(QColor("#875918"));
            model_->appendRow(cells);
        }
        const int visible = model_->rowCount();
        matchCount_->setText(QString("%1 项驱动").arg(visible));
        results_->setCurrentIndex(visible == 0 ? 1 : 0);
        if (visible) grid_->setCurrentIndex(model_->index(selectedRow == -1 ? 0 : selectedRow, 0));
        updateDetails();
    }

    JavaRuntimePreference pendingJava() const {
        return {static_cast<JavaRuntimeSource>(javaSource_->currentData().toInt()),
                javaPath_->text().trimmed()};
    }

    void updateJava() {
        const auto preference = pendingJava();
        const auto executable = quesail::javaRuntimeExecutable(preference);
        const bool managed = preference.source == JavaRuntimeSource::Managed;
        const bool jdbc = quesail::jdbcBridgeSupported();
        const bool downloadable = !quesail::driverDownload(DriverPackage::Java).asset.isEmpty();
        QString statusText;
        if (!jdbc)
            statusText = "此构建未包含 JDBC 连接组件。";
        else if (managed)
            statusText = executable.isEmpty()
                ? (downloadable ? "JRE 25 未安装。首次安装托管 JDBC 驱动时会自动下载。"
                                : "当前平台暂无托管 JRE，请选择系统 Java 或自定义路径。")
                : "JRE 25 已安装";
        else if (!executable.isEmpty())
            statusText = QString("Java %1  ·  %2")
                             .arg(quesail::javaRuntimeVersion(executable), executable);
        else
            statusText = preference.source == JavaRuntimeSource::System
                ? "未找到系统 Java 17 或更新版本。"
                : "请选择 Java 17 或更新版本的可执行文件或安装目录。";
        javaStatus_->setText(statusText);
        javaStatus_->setToolTip(executable);
        javaPathRow_->setVisible(preference.source == JavaRuntimeSource::Custom);
        javaSource_->setEnabled(jdbc && !installing_);
        javaPathRow_->setEnabled(jdbc && !installing_);
        javaSave_->setEnabled(jdbc && !installing_);
        javaLaunch_->setEnabled(jdbc && !installing_);
        const auto launch = quesail::javaLaunchSettings();
        const auto launchError = quesail::javaLaunchSettingsError(launch);
        javaLaunchStatus_->setText(launchError.isEmpty()
            ? QString("每个 Java 进程最大堆 %1 MiB，初始堆%2；%3 项额外参数，%4 项环境变量配置。")
                  .arg(launch.maximumHeapMiB)
                  .arg(launch.initialHeapMiB ? QString(" %1 MiB").arg(launch.initialHeapMiB) : QString("自动"))
                  .arg(launch.vmOptions.size()).arg(launch.environment.size() + launch.removedEnvironment.size())
            : "启动配置需要修正：" + launchError);
        javaInstall_->setVisible(jdbc && managed && executable.isEmpty() && downloadable);
        javaInstall_->setEnabled(!installing_);
    }

    void refreshCatalog() {
        const auto current = currentKind();
        entries_ = driverEntries();
        int transportWidth = grid_->columnWidth(1);
        const auto metrics = grid_->fontMetrics();
        for (const auto& entry : entries_)
            transportWidth = qMax(transportWidth, metrics.horizontalAdvance(entry.transport) + 24);
        grid_->setColumnWidth(1, transportWidth);
        updateJava();
        filterCatalog(current == DatabaseKind::Unknown ? selected_ : current);
    }

    void scanStorage() {
        const auto root = quesail::driverPackagesDirectory();
        if (scanning_ || root.isEmpty()) return;
        scanning_ = true;
        refresh_->setEnabled(false);
        for (auto* value : usage_) value->setText("计算中…");
        storageScan_.start(QRunnable::create([this, root] {
            std::array<qint64, 5> sizes{};
            const QDir base(root);
            QDirIterator files(root, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
            while (!closing_ && files.hasNext()) {
                const auto path = base.relativeFilePath(files.next());
                const auto kind = path.section('/', 0, 0);
                const auto bytes = files.fileInfo().size();
                sizes[0] += bytes;
                if (kind == "java") sizes[1] += bytes;
                else if (kind == "redis") sizes[2] += bytes;
                else if (path.endsWith(".jar", Qt::CaseInsensitive)) sizes[3] += bytes;
                else sizes[4] += bytes;
            }
            if (closing_) return;
            QMetaObject::invokeMethod(this, [this, sizes] {
                for (size_t i = 0; i < usage_.size(); ++i)
                    usage_[i]->setText(QLocale().formattedDataSize(sizes[i]));
                scanning_ = false;
                refresh_->setEnabled(true);
            }, Qt::QueuedConnection);
        }));
    }

    void changePage() {
        const auto next = page();
        pages_->setCurrentWidget(next == Page::Storage ? storage_ : catalog_);
        heading_->setText(navigation_->currentItem()->text());
        refresh_->setEnabled(next != Page::Storage || !scanning_);
        if (next == Page::Storage) {
            scanStorage();
            return;
        }
        const bool jdbc = next == Page::Jdbc;
        javaPanel_->setVisible(jdbc);
        family_->setVisible(!jdbc);
        filterCatalog(currentKind());
    }

    void buildCatalog() {
        catalog_ = new QWidget(pages_);
        auto* layout = new QVBoxLayout(catalog_);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(12);

        javaPanel_ = new QFrame(catalog_);
        javaPanel_->setObjectName("driverPanel");
        auto* java = new QVBoxLayout(javaPanel_);
        auto* javaHeader = new QHBoxLayout;
        javaHeader->addWidget(label(javaPanel_, "Java 运行时", "driverSection"));
        javaSource_ = new Select(javaPanel_);
        javaSource_->setObjectName("javaRuntimeSource");
        javaSource_->setAccessibleName("Java 运行时来源");
        javaSource_->addItem("Quesail 托管 JRE", int(JavaRuntimeSource::Managed));
        javaSource_->addItem("系统 Java", int(JavaRuntimeSource::System));
        javaSource_->addItem("自定义路径", int(JavaRuntimeSource::Custom));
        javaHeader->addWidget(javaSource_);
        javaHeader->addStretch();
        javaLaunch_ = new PushButton("启动配置", javaPanel_);
        javaLaunch_->setObjectName("configureJavaLaunch");
        javaLaunch_->setAutoDefault(false);
        javaHeader->addWidget(javaLaunch_);
        javaSave_ = new PushButton("保存", javaPanel_);
        javaSave_->setObjectName("saveJavaRuntime");
        javaSave_->setAutoDefault(false);
        javaSave_->setProperty("primary", true);
        javaHeader->addWidget(javaSave_);
        java->addLayout(javaHeader);

        javaPathRow_ = new QWidget(javaPanel_);
        auto* location = new QHBoxLayout(javaPathRow_);
        location->setContentsMargins(0, 0, 0, 0);
        javaPath_ = new TextInput(javaPathRow_);
        javaPath_->setObjectName("javaRuntimePath");
        javaPath_->setAccessibleName("Java 安装路径");
        javaPath_->setPlaceholderText("Java 可执行文件或安装目录");
        location->addWidget(javaPath_, 1);
        auto* browse = new PushButton("浏览", javaPathRow_);
        browse->setAutoDefault(false);
        location->addWidget(browse);
        java->addWidget(javaPathRow_);
        const auto saved = quesail::javaRuntimePreference().value_or(JavaRuntimePreference{});
        javaSource_->setCurrentIndex(javaSource_->findData(int(saved.source)));
        javaPath_->setText(saved.path);

        auto* runtime = new QHBoxLayout;
        javaStatus_ = label(javaPanel_, {}, "driverMuted");
        javaStatus_->setAccessibleName("Java 运行时状态");
        javaStatus_->setWordWrap(true);
        javaStatus_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        runtime->addWidget(javaStatus_, 1);
        javaInstall_ = new PushButton("安装", javaPanel_);
        javaInstall_->setObjectName("installManagedJava");
        javaInstall_->setAccessibleName("安装托管 Java 25");
        javaInstall_->setAutoDefault(false);
        javaInstall_->setProperty("primary", true);
        runtime->addWidget(javaInstall_);
        java->addLayout(runtime);
        javaLaunchStatus_ = label(javaPanel_, {}, "driverMuted");
        javaLaunchStatus_->setObjectName("javaLaunchStatus");
        javaLaunchStatus_->setWordWrap(true);
        java->addWidget(javaLaunchStatus_);
        connect(javaLaunch_, &QPushButton::clicked, this, [this] {
            JavaLaunchDialog dialog(this);
            if (dialog.exec() != QDialog::Accepted) return;
            updateJava();
            status_->setText("Java 启动配置已保存。已有连接不受影响，重新连接后使用新配置。");
        });
        connect(javaSource_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { updateJava(); });
        connect(javaPath_, &QLineEdit::textChanged, this, [this] { updateJava(); });
        connect(browse, &QPushButton::clicked, this, [this] {
            const auto path = QFileDialog::getOpenFileName(this, "选择 Java 可执行文件", javaPath_->text());
            if (!path.isEmpty()) javaPath_->setText(path);
        });
        connect(javaSave_, &QPushButton::clicked, this, [this] {
            const auto preference = pendingJava();
            if (preference.source != JavaRuntimeSource::Managed &&
                quesail::javaRuntimeExecutable(preference).isEmpty()) {
                status_->setText("请选择可用的 Java 17 或更新版本后再保存。");
                return;
            }
            if (!quesail::saveJavaRuntimePreference(preference)) {
                status_->setText("无法保存 Java 运行时设置。");
                return;
            }
            refreshCatalog();
            status_->setText("Java 运行时设置已保存。新建 JDBC 连接将使用此设置。");
        });
        connect(javaInstall_, &QPushButton::clicked, this, [this] { install(DriverPackage::Java); });
        layout->addWidget(javaPanel_);

        auto* controls = new QHBoxLayout;
        search_ = new TextInput(catalog_);
        search_->setObjectName("driverSearch");
        search_->setAccessibleName("搜索驱动");
        search_->setPlaceholderText("搜索驱动名称、协议或版本");
        search_->setClearButtonEnabled(true);
        controls->addWidget(search_, 1);
        family_ = new Select(catalog_);
        family_->setObjectName("driverFamily");
        family_->setAccessibleName("驱动分类");
        family_->addItem("全部分类", int(Family::All));
        family_->addItem("关系型数据库", int(Family::Relational));
        family_->addItem("国产数据库", int(Family::Domestic));
        family_->addItem("嵌入式数据库", int(Family::Embedded));
        family_->addItem("数仓与分析", int(Family::Analytics));
        family_->addItem("文档与缓存", int(Family::Document));
        family_->addItem("消息系统", int(Family::Messaging));
        controls->addWidget(family_);
        filter_ = new Select(catalog_);
        filter_->setObjectName("driverState");
        filter_->setAccessibleName("驱动状态");
        filter_->addItem("全部状态", int(State::All));
        for (const auto state : {State::Available, State::Setup, State::Unavailable})
            filter_->addItem(stateLabel(state), int(state));
        controls->addWidget(filter_);
        layout->addLayout(controls);

        results_ = new QStackedWidget(catalog_);
        grid_ = new ObjectGrid(results_);
        grid_->setObjectName("driverTable");
        grid_->setAccessibleName("驱动目录");
        model_ = new QStandardItemModel(0, 4, grid_);
        model_->setHorizontalHeaderLabels({"驱动", "接口", "状态", "组件版本"});
        grid_->setModel(model_);
        grid_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        // The current row controls the details. Avoid Qt Cocoa's synthetic
        // selected table cells, which can be invalidated by accessibility scans.
        grid_->setSelectionMode(QAbstractItemView::NoSelection);
        grid_->setItemDelegate(new CurrentDriverRowDelegate(*grid_));
        grid_->setAlternatingRowColors(true);
        grid_->setShowGrid(false);
        grid_->setWordWrap(false);
        grid_->setIconSize(QSize(24, 24));
        grid_->verticalHeader()->hide();
        grid_->verticalHeader()->setDefaultSectionSize(36);
        grid_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        grid_->horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);
        grid_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        grid_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
        grid_->setColumnWidth(1, 126);
        grid_->setColumnWidth(2, 125);
        grid_->setColumnWidth(3, 96);
        results_->addWidget(grid_);
        auto* empty = label(results_, "没有匹配的驱动。请调整搜索或筛选条件。", "driverMuted");
        empty->setAlignment(Qt::AlignCenter);
        empty->setWordWrap(true);
        results_->addWidget(empty);
        layout->addWidget(results_, 1);

        matchCount_ = label(catalog_, {}, "driverMuted");
        layout->addWidget(matchCount_);
        details_ = new QFrame(catalog_);
        details_->setObjectName("driverPanel");
        auto* detail = new QHBoxLayout(details_);
        auto* detailCopy = new QVBoxLayout;
        detailName_ = label(details_, {}, "driverSection");
        detailText_ = label(details_, {}, "driverMuted");
        detailText_->setWordWrap(true);
        detailText_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        detailCopy->addWidget(detailName_);
        detailCopy->addWidget(detailText_);
        detail->addLayout(detailCopy, 1);
        localJar_ = new PushButton("为此连接选择 JAR", details_);
        localJar_->setObjectName("chooseConnectionDriverJar");
        localJar_->setAutoDefault(false);
        action_ = new PushButton(details_);
        action_->setAutoDefault(false);
        action_->setObjectName("driverInstall");
        action_->setProperty("primary", true);
        detail->addWidget(localJar_, 0, Qt::AlignVCenter);
        detail->addWidget(action_, 0, Qt::AlignVCenter);
        layout->addWidget(details_);
        pages_->addWidget(catalog_);

        connect(grid_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
                [this] {
                    grid_->viewport()->update();
                    updateDetails();
                });
        const auto refilter = [this] { filterCatalog(currentKind()); };
        connect(search_, &QLineEdit::textChanged, this, refilter);
        connect(family_, qOverload<int>(&QComboBox::currentIndexChanged), this, refilter);
        connect(filter_, qOverload<int>(&QComboBox::currentIndexChanged), this, refilter);
        connect(action_, &QPushButton::clicked, this, [this] {
            const auto* entry = currentEntry();
            if (!entry) return;
            if (entry->package && !entry->installed) install(*entry->package);
            else if (!entry->vendorUrl.isEmpty()) QDesktopServices::openUrl(entry->vendorUrl);
        });
        connect(localJar_, &QPushButton::clicked, this, [this] {
            const auto path = QFileDialog::getOpenFileName(this, "选择此连接的厂商 JDBC JAR", {}, "JDBC 驱动 (*.jar)");
            const QFileInfo jar(path);
            if (path.isEmpty()) return;
            if (!jar.isFile() || !jar.isReadable() || jar.suffix().compare("jar", Qt::CaseInsensitive) != 0) {
                status_->setText("请选择可读取的 .jar 文件。");
                return;
            }
            returnToConnection(jar.absoluteFilePath());
        });
    }

    void buildStorage() {
        storage_ = new QWidget(pages_);
        auto* layout = new QVBoxLayout(storage_);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(12);
        auto* summary = new QFrame(storage_);
        summary->setObjectName("driverPanel");
        auto* overview = new QVBoxLayout(summary);
        overview->setContentsMargins(14, 12, 14, 14);
        overview->setSpacing(10);

        auto* header = new QHBoxLayout;
        header->addWidget(label(summary, "托管组件", "driverSection"));
        header->addStretch();
        auto* totalLabel = label(summary, "总占用", "driverMuted");
        header->addWidget(totalLabel);
        usage_[0] = label(summary, "—", "driverStorageTotal");
        usage_[0]->setAccessibleName(totalLabel->text());
        header->addWidget(usage_[0]);
        overview->addLayout(header);

        struct Metric { const char* name; QuickActionIcon icon; };
        constexpr std::array metrics{
            Metric{"托管 Java", QuickActionIcon::Terminal},
            Metric{"原生组件", QuickActionIcon::Plug},
            Metric{"JDBC 驱动 JAR", QuickActionIcon::Document},
            Metric{"其他文件", QuickActionIcon::Folder},
        };
        auto* cards = new QHBoxLayout;
        cards->setSpacing(8);
        for (size_t i = 0; i < metrics.size(); ++i) {
            const auto& metric = metrics[i];
            auto* card = new QFrame(summary);
            card->setObjectName("driverStorageMetric");
            auto* content = new QVBoxLayout(card);
            content->setContentsMargins(10, 9, 10, 9);
            content->setSpacing(5);
            auto* caption = new QHBoxLayout;
            caption->setSpacing(5);
            auto* glyph = label(card);
            glyph->setPixmap(quickActionIcon(metric.icon, false).pixmap(14, 14));
            caption->addWidget(glyph);
            caption->addWidget(label(card, QString::fromUtf8(metric.name), "driverMuted"), 1);
            content->addLayout(caption);
            auto* value = label(card, "—", "driverStorageValue");
            value->setAccessibleName(QString::fromUtf8(metric.name));
            content->addWidget(value);
            usage_[i + 1] = value;
            cards->addWidget(card, 1);
        }
        overview->addLayout(cards);
        layout->addWidget(summary);

        auto* location = new QFrame(storage_);
        location->setObjectName("driverPanel");
        auto* directory = new QVBoxLayout(location);
        directory->setContentsMargins(14, 12, 14, 12);
        directory->setSpacing(8);
        directory->addWidget(label(location, "Quesail 组件目录", "driverSection"));
        const auto root = quesail::driverPackagesDirectory();
        auto* path = new TextInput(QDir::toNativeSeparators(root), location);
        path->setObjectName("driverStoragePath");
        path->setAccessibleName("Quesail 组件目录");
        path->setReadOnly(true);
        auto* row = new QHBoxLayout;
        row->addWidget(path, 1);
        auto* open = new PushButton("打开目录", location);
        open->setAutoDefault(false);
        open->setObjectName("openDriverStoragePath");
        open->setIcon(quickActionIcon(QuickActionIcon::Open, false));
        open->setEnabled(!root.isEmpty());
        row->addWidget(open);
        directory->addLayout(row);
        auto* explanation = label(location, "空间统计仅包含 Quesail 托管目录中的可见文件。", "driverMuted");
        explanation->setWordWrap(true);
        directory->addWidget(explanation);
        connect(open, &QPushButton::clicked, this, [this, root] {
            if (!QDir().mkpath(root) || !QDesktopServices::openUrl(QUrl::fromLocalFile(root)))
                status_->setText("无法打开组件目录，请检查路径和权限。");
        });
        layout->addWidget(location);
        layout->addStretch();
        pages_->addWidget(storage_);
    }

public:
    explicit DriverManagerPane(QWidget* parent) : WorkspacePane(parent) {
        kind = quesail::WorkspaceTabKind::DriverManager;
        setObjectName("driverManagerPane");
        auto* shell = new QVBoxLayout(this);
        shell->setContentsMargins(16, 16, 16, 12);
        shell->setSpacing(12);
        auto* workspace = new QHBoxLayout;
        workspace->setSpacing(20);
        navigation_ = new CategoryList(this);
        navigation_->setObjectName("driverSections");
        navigation_->setAccessibleName("驱动管理导航");
        navigation_->addItems({"驱动目录", "JDBC 与 Java", "存储占用"});
        navigation_->setFixedWidth(142);
        workspace->addWidget(navigation_);

        auto* right = new QVBoxLayout;
        right->setSpacing(12);
        auto* header = new QHBoxLayout;
        heading_ = label(this, {}, "driverHeading");
        refresh_ = new PushButton("刷新", this);
        refresh_->setAutoDefault(false);
        refresh_->setObjectName("driverRefresh");
        refresh_->setIcon(objectIcon("refresh"));
        header->addWidget(heading_, 1);
        header->addWidget(refresh_);
        right->addLayout(header);
        pages_ = new QStackedWidget(this);
        buildCatalog();
        buildStorage();
        right->addWidget(pages_, 1);
        workspace->addLayout(right, 1);
        shell->addLayout(workspace, 1);

        auto* footer = new QHBoxLayout;
        status_ = label(this, {}, "driverMuted");
        status_->setWordWrap(true);
        footer->addWidget(status_, 1);
        progress_ = new QProgressBar(this);
        progress_->setFixedWidth(128);
        progress_->hide();
        footer->addWidget(progress_);
        returnToConnection_ = new PushButton("返回连接设置", this);
        returnToConnection_->setObjectName("returnToDriverConnection");
        returnToConnection_->setAutoDefault(false);
        returnToConnection_->setMinimumHeight(34);
        connectionForm::buttonIcon(returnToConnection_, "arrow-left");
        returnToConnection_->hide();
        footer->addWidget(returnToConnection_);
        shell->addLayout(footer);
        connect(returnToConnection_, &QPushButton::clicked, this, [this] { returnToConnection(); });
        connect(navigation_, &QListWidget::currentRowChanged, this, [this] { changePage(); });
        connect(refresh_, &QPushButton::clicked, this, [this] {
            if (page() == Page::Storage) scanStorage();
            else refreshCatalog();
        });
        applyTheme(this);
        setStyleSheet(styleSheet() + R"(
            QLabel#driverHeading { font-size:22px; font-weight:600; }
            QLabel#driverSection { font-size:13px; font-weight:600; }
            QLabel#driverMuted { color:#52677d; }
            QFrame#driverPanel { background:#f1f5f9; border:1px solid #d5dfe9; border-radius:6px; }
            QFrame#driverStorageMetric { background:#ffffff; border:1px solid #d5e0eb; border-radius:6px; }
            QLabel#driverStorageTotal { color:#215584; font-size:20px; font-weight:600; }
            QLabel#driverStorageValue { color:#253f56; font-size:16px; font-weight:600; }
            QPushButton#openDriverStoragePath {
                background:#ffffff; border:1px solid #cbd9e7; border-radius:5px;
            }
            QPushButton#openDriverStoragePath:hover { background:#e4eff9; border-color:#a9c6e0; }
            QTableView#driverTable { border:1px solid #d5dfe9; }
            QPushButton#returnToDriverConnection {
                padding:4px 12px; border:1px solid #bdd2e4; border-radius:6px;
                background:#edf5fc; color:#164e79;
            }
            QPushButton#returnToDriverConnection:hover { background:#e1effa; border-color:#9bbcd5; }
            QPushButton#returnToDriverConnection:focus { border-color:#2277ad; }
            QPushButton#returnToDriverConnection:pressed { background:#d4e6f6; }
            QPushButton#returnToDriverConnection:disabled { background:#f1f5f9; color:#8395a6; }
        )");
        navigation_->setStyleSheet(R"(
            QListWidget#driverSections { background:#edf2f7; border:1px solid #d5dfe9; border-radius:6px; padding:6px; }
            QListWidget#driverSections::item { padding:11px 9px; border-radius:4px; }
            QListWidget#driverSections::item:hover { background:#e3ecf6; }
            QListWidget#driverSections::item:selected { background:#d9e8f8; color:#21558a; }
        )");
        storageScan_.setMaxThreadCount(1);
        connect(&extract_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) reset("无法运行系统 tar");
        });
        connect(&extract_, qOverload<int,QProcess::ExitStatus>(&QProcess::finished), this,
                [this](int code, QProcess::ExitStatus exit) {
            if (!stage_) return;
            const QDir root(stage_->filePath("payload"));
            const auto target = quesail::driverPackageDirectory(package_);
            const bool java = package_ == DriverPackage::Java;
            const QString installedFile = java ? QDir(target).relativeFilePath(quesail::javaPackageExecutable())
                                               : quesail::redisPackageLibraryName();
            const QFileInfo file(root.filePath(installedFile));
            if (code || exit != QProcess::NormalExit || !file.isFile() ||
                !file.canonicalFilePath().startsWith(root.canonicalPath() + '/') ||
                (java && (!file.isExecutable() || !QFileInfo(root.filePath("release")).isFile()))) {
                reset("组件解压失败，或组件内容与平台不匹配。");
                return;
            }
            if (!QDir().rename(root.absolutePath(), target)) { reset("无法安装组件，请检查目录权限。"); return; }
            const auto next = jdbcAfterJava_;
            reset(java ? "Java 运行时已安装。" : "Redis 原生驱动已安装。");
            if (java && next) install(*next);
        });
        navigation_->setCurrentRow(int(Page::Catalog));
        refreshCatalog();
    }

    void openForConnection(DatabaseKind driver, std::function<void(QString)> resume) {
        selected_ = driver;
        resumeConnection_ = std::move(resume);
        returnToConnection_->show();
        const QSignalBlocker searchBlock(search_), familyBlock(family_), filterBlock(filter_);
        search_->clear();
        family_->setCurrentIndex(0);
        filter_->setCurrentIndex(0);
        navigation_->setCurrentRow(quesail::usesJdbcDriver(driver) ? int(Page::Jdbc) : int(Page::Catalog));
        filterCatalog(driver);
    }

    bool returnToConnection(QString jar = {}) {
        if (!resumeConnection_) return false;
        auto resume = std::exchange(resumeConnection_, {});
        selected_ = DatabaseKind::Unknown;
        returnToConnection_->hide();
        updateDetails();
        resume(std::move(jar));
        return true;
    }

    QJsonObject sessionState() const override {
        return {{"kind", "driverManager"}, {"section", navigation_->currentRow()}};
    }

    void restoreSection(int section) {
        if (section >= 0 && section < navigation_->count()) navigation_->setCurrentRow(section);
    }

    ~DriverManagerPane() override {
        closing_ = true;
        storageScan_.waitForDone();
        if (reply_) { reply_->disconnect(this); reply_->abort(); }
        if (extract_.state() != QProcess::NotRunning) {
            extract_.disconnect(this);
            extract_.kill();
            extract_.waitForFinished(1000);
        }
    }
};
}

void MainWindow::openDriverManager(quesail::DatabaseKind selected, std::function<void(QString)> resume,
                                   int savedSection) {
    DriverManagerPane* pane = nullptr;
    for (int i = 0; i < tabs_->count() && !pane; ++i)
        pane = dynamic_cast<DriverManagerPane*>(tabs_->widget(i));
    if (!pane) {
        pane = new DriverManagerPane(tabs_);
        addWorkspaceTab(pane, "驱动与运行时");
    }
    if (resume) pane->openForConnection(selected, std::move(resume));
    else if (savedSection >= 0) pane->restoreSection(savedSection);
    tabs_->setCurrentWidget(pane);
}

bool MainWindow::returnFromDriverManager(WorkspacePane* workspace) {
    auto* pane = dynamic_cast<DriverManagerPane*>(workspace);
    return pane && pane->returnToConnection();
}
