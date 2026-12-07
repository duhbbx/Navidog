#include "main_window.hpp"
#include "database_action_form.hpp"
#include "data_pane.hpp"
#include "message_dialog.hpp"
#include "navigation_pane.hpp"
#include "query_session_controller.hpp"
#include "table_pane.hpp"
#include "quesail/tablespaces.hpp"

#include <algorithm>
#include <array>

#include <QDialogButtonBox>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QUuid>

namespace {
using Action = quesail::TablespaceAction;
using Family = quesail::TablespaceFamily;
namespace ui = quesail::ui;
namespace appearance = ui::databaseActionForm;

class TablespaceDialog final : public ui::Dialog {
public:
    using ui::Dialog::Dialog;
    void setRunning(bool running) { running_ = running; }
    void reject() override {
        if (!running_) ui::Dialog::reject();
    }
private:
    bool running_ = false;
};

QString operationHint(Family family, quesail::DatabaseKind kind, Action action, bool temporary, bool relative) {
    if (action == Action::DropWithContents)
        return "Db2 会永久删除该表空间及其中的数据，关联对象可能被删除或失效。";
    if (action == Action::Drop) {
        if (family == Family::MySql)
            return "只能删除空表空间。MySQL 会移除关联的数据文件。";
        if (family == Family::Oracle)
            return "只能删除空表空间。由 Oracle 管理的关联文件可能同时被删除。";
        if (family == Family::OceanBaseOracle || family == Family::OceanBaseMySql)
            return "只能删除没有对象的逻辑表空间。物理存储由 OceanBase 管理。";
        if (family == Family::Dameng)
            return "只能删除空表空间。达梦会同时移除该表空间的数据文件。";
        if (family == Family::YashanDb) return "只能删除空表空间。崖山默认保留关联文件。";
        return "只能删除空表空间。PostgreSQL 会移除目录中的表空间数据结构。";
    }
    if (action == Action::Create && family == Family::PostgreSql) {
        if (quesail::usesGaussJdbc(kind) || kind==quesail::DatabaseKind::GBase8c) {
            return relative
                ? "相对目录位于各节点数据目录的 pg_location 下，最多两级。"
                : "请填写数据库服务账户可读写的服务器目录。";
        }
        return "请填写 PostgreSQL 服务器上已存在的空目录，该目录应由数据库服务账户拥有。";
    }
    if (action == Action::Create && (family == Family::OceanBaseOracle || family == Family::OceanBaseMySql))
        return "创建当前租户的逻辑表空间。物理存储由 OceanBase 管理。";
    if (action == Action::Create && family == Family::Oracle)
        return temporary
            ? "文件路径留空时，由 Oracle 创建临时文件。这需要服务器已配置 Oracle Managed Files。"
            : "文件路径留空时，由 Oracle 创建数据文件。这需要服务器已配置 Oracle Managed Files。";
    if (action == Action::Create && family == Family::MySql)
        return "请填写 MySQL 服务器上的新 .ibd 文件名，或已配置的外部目录中的路径。";
    if (action == Action::Create && family == Family::Db2)
        return "由 Db2 的默认存储组自动分配容器。";
    if ((action == Action::Create || action == Action::AddFile) && family == Family::Dameng)
        return "请填写达梦服务器上的新数据文件路径。初始大小由服务器按数据库页大小校验。";
    if (action == Action::SetDatabaseDefault) {
        if (family == Family::PostgreSql)
            return "迁移会移动原默认表空间内的数据库文件。执行前请关闭目标数据库的会话，目标表空间须无此库对象。";
        return "Oracle 会调整用户的默认存储位置。已有对象仍保留在原表空间。";
    }
    if (action == Action::SetDatabaseTemporaryDefault)
        return "Oracle 会把使用原默认临时表空间的用户转到所选表空间。";
    if (action == Action::RenameFile)
        return "重命名后可对照服务器文件位置，再将表空间联机。";
    if (action == Action::DropFile && family == Family::Dameng)
        return "达梦会校验文件能否移除。成功后服务器数据文件将删除。";
    if (action == Action::ResizeFile && family == Family::Dameng)
        return "达梦会检查新大小能否容纳已分配的数据页。";
    if (action == Action::DropFile && family == Family::YashanDb)
        return "崖山会校验文件是否为空并可移除。";
    if (action == Action::ResizeFile && family == Family::YashanDb)
        return "崖山会校验新大小以及文件中已分配的数据。";
    if (action == Action::DropFile)
        return "Oracle 只允许移除可删除的空文件，成功后同时删除服务器上的文件。";
    if (action == Action::ResizeFile)
        return "缩小文件时，Oracle 会检查新大小是否覆盖已分配的区。";
    if (action == Action::SetAutoExtendSize)
        return "步长按 4 MiB 调整。填 0 使用服务器默认步长。";
    if (action == Action::ConfigureDb2Growth)
        return "增长量和上限按成员生效，留空使用当前设置或数据库默认值。关闭自动增长会清除原有增长量和上限。";
    if (action == Action::SetDb2Prefetch)
        return "Db2 会在读取前预取所选页数。输入 AUTOMATIC 由数据库计算预取大小。";
    if (action == Action::MoveIndex && family == Family::PostgreSql)
        return "迁移期间 PostgreSQL 会锁定索引。提交前将复核索引身份和目标表空间。";
    if (action == Action::MoveIndex && family == Family::Dameng)
        return "达梦会在所选表空间替换索引。重建期间，相关表的写入可能需要等待。";
    if (action == Action::MoveIndex && family == Family::YashanDb)
        return "崖山会在所选表空间重建索引段。重建期间，相关表的写入可能需要等待。";
    if (action == Action::MoveIndex)
        return family == Family::OceanBaseOracle
            ? "将索引关联到所选逻辑表空间。"
            : "Oracle 会在所选表空间重建索引段。重建期间，相关表的写入可能需要等待。";
    if (action == Action::Offline)
        return "脱机后，位于此表空间中的对象暂时不可用。";
    if (action == Action::ReadOnly)
        return "此表空间中的现有对象仍可读取，写入会被数据库拒绝。";
    if (action == Action::Encrypt || action == Action::Decrypt)
        return "数据库会重写表空间中的数据。处理时间取决于数据量，并受服务器加密配置限制。";
    return {};
}
}

void MainWindow::tablespaceDialog(const QString& id, const quesail::CatalogNode& node, Action action) {
    if (service_.busy())
        return;
    if (action == Action::DropWithContents && hasConnectionDrafts(id)) {
        status_->setText("请先处理此连接的对象草稿和未提交事务");
        return;
    }
    const auto current = std::find_if(profiles_.cbegin(), profiles_.cend(),
        [&](const auto& profile) { return profile.id == id; });
    if (action == Action::Create && current != profiles_.cend() &&
        quesail::oceanBaseTablespaceDdlLimited(*current, node)) {
        ui::MessageDialog::information(this, "新建表空间",
            "当前租户使用 OceanBase 社区版，支持浏览表空间目录，创建表空间需要支持此功能的版本。"
            + (current->serverVersion.isEmpty() ? QString{} : "\n\n服务器版本 " + current->serverVersion));
        return;
    }
    const auto target = databaseToolProfile(id, node);
    if (!target || !quesail::tablespaceActions(*target, node).contains(action))
        return;
    const auto family = quesail::tablespaceFamily(target->driver);
    const bool byName = family == Family::OceanBaseMySql && node.kind == "tablespaces";
    const bool moveDatabase = action == Action::SetDatabaseDefault && node.kind == "database";
    const bool oceanBaseDefault = moveDatabase && family == Family::OceanBaseMySql;
    const bool yugabyteDefault = moveDatabase && family==Family::Yugabyte;
    const bool moveIndex = action == Action::MoveIndex;
    const auto title = oceanBaseDefault || yugabyteDefault || (moveDatabase && family==Family::GBase8a) ? QString("设置数据库默认表空间") :
        moveDatabase ? QString("迁移数据库表空间") : quesail::tablespaceActionName(action);
    const auto targetName = moveDatabase ? node.database : moveIndex ? node.name : node.object;
    const auto context = targetName.isEmpty() ? target->name : target->name + " / " + targetName;
    const bool create = action == Action::Create;
    const bool configureGrowth = action == Action::ConfigureFileGrowth;
    const bool db2Growth = action == Action::ConfigureDb2Growth;
    const bool resizeFile = action == Action::ResizeFile;
    const bool dropFile = action == Action::DropFile;
    const bool renameFile = action == Action::RenameFile;
    const bool autoExtendSize = action == Action::SetAutoExtendSize;
    const bool selectFile = configureGrowth || resizeFile || dropFile || renameFile;
    const bool setLogging = action == Action::SetLogging || action == Action::SetForceLogging;
    const bool drop = action == Action::Drop || action == Action::DropWithContents || dropFile;
    TablespaceDialog dialog(this);
    dialog.setObjectName("tablespaceDialog");
    dialog.setProperty("databaseAction", true);
    dialog.setWindowTitle(title);
    dialog.resize(660, create || configureGrowth ? 480 : 395);
    auto* layout = appearance::layout(dialog, title, context, "database");
    auto* fields = ui::connectionForm::section(layout, "设置", "sliders-horizontal");
    fields->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    auto* form = fields->parentWidget();
    const auto input = [&](const QString& label, const char* id, const QString& text = {}) {
        auto* box = new ui::TextInput(form);
        box->setObjectName(id);
        box->setProperty("databaseActionInput", true);
        box->setText(text);
        fields->addRow(label, box);
        return box;
    };
    auto* name = create || byName || oceanBaseDefault || action == Action::Rename
        ? input(create || byName || oceanBaseDefault ? "表空间名称" : "新名称", "tablespaceName",
                byName || oceanBaseDefault ? QString{} : node.object) : nullptr;
    if (oceanBaseDefault) name->setPlaceholderText("留空继承租户默认表空间");
    auto* owner = (create && family == Family::PostgreSql) || action == Action::SetOwner
        ? input("所有者", "tablespaceOwner", node.tableProperties.value("owner").toString()) : nullptr;
    if (owner && create) owner->setPlaceholderText("当前角色");

    auto* type = create && (family == Family::Oracle || family == Family::Db2 || family == Family::YashanDb) ? new ui::Select(form) : nullptr;
    if (type) {
        type->setObjectName("tablespaceType");
        type->addItems(family == Family::Db2 ? QStringList{"常规", "大型", "用户临时"} : QStringList{"永久", "临时"});
        fields->addRow("类型", type);
    }
    auto* bigfile = type && family == Family::Oracle ? new ui::CheckBox("使用单个大文件", form) : nullptr;
    if (bigfile) {
        bigfile->setObjectName("tablespaceBigfile");
        fields->addRow("大文件模式", bigfile);
    }
    auto* location = (create && family != Family::Db2 && family != Family::OceanBaseOracle &&
        family != Family::OceanBaseMySql && family!=Family::Yugabyte) || action == Action::AddFile
        ? input((family == Family::PostgreSql || family==Family::GBase8a) ? "服务器目录" : "数据文件", "tablespaceLocation") : nullptr;
    auto* newFilePath = renameFile ? input("新服务器路径", "tablespaceNewFilePath") : nullptr;
    if (location && family == Family::Oracle) location->setPlaceholderText("可由 Oracle 管理");
    auto* segmentLocations=create && target->driver==quesail::DatabaseKind::Cloudberry
        ? new ui::MultiLineInput(form) : nullptr;
    if (segmentLocations) {
        segmentLocations->setObjectName("tablespaceSegmentLocations");
        segmentLocations->setPlaceholderText("可选，每行填写一个内容 ID 和路径，例如 0=/data/ts0");
        segmentLocations->setMaximumHeight(84);
        fields->addRow("分段目录",segmentLocations);
    }
    auto* encryption = (family == Family::OceanBaseOracle || family == Family::OceanBaseMySql) &&
        (create || action == Action::Encrypt)
        ? new ui::Select(form) : nullptr;
    if (encryption) {
        encryption->setObjectName("tablespaceEncryption");
        if (create) encryption->addItem("不加密", QString{});
        auto algorithms = QStringList{"AES-256", "AES-128", "AES-192", "SM4-CBC"};
        if (family == Family::OceanBaseMySql) algorithms << "AES-256-GCM" << "AES-128-GCM" << "AES-192-GCM" << "SM4-GCM";
        for (const auto& algorithm : algorithms) encryption->addItem(algorithm,algorithm);
        fields->addRow("加密算法", encryption);
    }
    auto* relative = create && (quesail::usesGaussJdbc(target->driver) || target->driver==quesail::DatabaseKind::GBase8c)
        ? new ui::CheckBox("使用相对目录", form) : nullptr;
    if (relative) {
        relative->setObjectName("tablespaceRelativeLocation");
        fields->addRow({}, relative);
    }
    auto* size = (create && (family == Family::Oracle || family == Family::Dameng || family == Family::YashanDb)) ||
        action == Action::AddFile || resizeFile || action == Action::Shrink || autoExtendSize
        ? new QSpinBox(form) : nullptr;
    if (size) {
        size->setObjectName("tablespaceSize");
        const auto originalStep = int(node.tableProperties.value("autoExtendBytes").toLongLong() / 1048576);
        size->setRange(autoExtendSize ? 0 : 1, autoExtendSize ?
            node.tableProperties.value("maxAutoExtendMiB").toInt() : resizeFile ? 67108864 : 1048576);
        size->setSingleStep(autoExtendSize ? 4 : 1);
        size->setValue(autoExtendSize ? originalStep : 64);
        size->setSuffix(" MiB");
        fields->addRow(autoExtendSize ? "扩展步长" : action == Action::Shrink ? "保留大小" :
            resizeFile ? "新文件大小" : "初始大小", size);
    }
    auto* fileLimit = action == Action::SetFileLimit ? new QSpinBox(form) : nullptr;
    if (fileLimit) {
        fileLimit->setObjectName("tablespaceFileLimit");
        fileLimit->setRange(std::max(64, node.tableProperties.value("files").toInt()),8191);
        fileLimit->setValue(node.tableProperties.value("fileLimit").toInt());
        fields->addRow("文件数量上限", fileLimit);
    }
    auto* defaultSpace = action == Action::SetDatabaseDefault || action == Action::SetDatabaseTemporaryDefault
        ? appearance::message("正在读取…") : nullptr;
    if (defaultSpace) {
        defaultSpace->setObjectName("tablespaceCurrentDefault");
        fields->addRow("当前默认表空间", defaultSpace);
    }
    auto* segment = moveIndex ? new ui::Select(form) : nullptr;
    if (segment) {
        segment->setObjectName("oracleIndexStorageSegment");
        segment->addItem("正在读取索引目录…");
        segment->setEnabled(false);
        fields->addRow("索引段", segment);
    }
    auto* destination = (moveDatabase && !oceanBaseDefault) || moveIndex ? new ui::Select(form) : nullptr;
    if (destination) {
        destination->setObjectName(moveIndex ? "oracleIndexTablespaceTarget" : "databaseDefaultTablespaceTarget");
        destination->addItem("正在读取表空间…");
        destination->setEnabled(false);
        fields->addRow("目标表空间", destination);
    }
    auto* file = selectFile ? new ui::Select(form) : nullptr;
    auto* autoExtend = configureGrowth ? new ui::CheckBox("启用自动扩展", form) : nullptr;
    auto* step = configureGrowth ? new QSpinBox(form) : nullptr;
    auto* limit = configureGrowth ? new QSpinBox(form) : nullptr;
    const int stepUnitKiB = family == Family::Dameng ? 1024 : 1;
    if (file) {
        file->setObjectName("tablespaceDataFile");
        file->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        file->setMinimumContentsLength(25);
        file->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        file->addItem("正在读取数据文件…");
        file->setEnabled(false);
        fields->addRow(node.detail == "TEMPORARY" ? "临时文件" : "数据文件", file);
    }
    if (configureGrowth) {
        autoExtend->setObjectName("tablespaceAutoExtend");
        fields->addRow({}, autoExtend);
        step->setObjectName("tablespaceGrowthStep");
        step->setRange(1, 2048 * 1024 / stepUnitKiB);
        step->setSuffix(stepUnitKiB == 1024 ? " MiB" : " KiB");
        fields->addRow("扩展步长", step);
        limit->setObjectName("tablespaceGrowthLimit");
        limit->setRange(1, 67108864);
        limit->setSuffix(" MiB");
        fields->addRow("最大文件大小", limit);
    }
    const auto oldLogging = action == Action::SetLogging ? node.tableProperties.value("logging").toString() == "LOGGING"
                                                             : node.tableProperties.value("forceLogging").toString() == "YES";
    auto* logging = setLogging ? new ui::CheckBox("启用", form) : nullptr;
    if (logging) {
        logging->setObjectName("tablespaceLoggingEnabled");
        logging->setChecked(oldLogging);
        fields->addRow(action == Action::SetLogging ? "默认日志" : "强制日志", logging);
    }
    auto* comment = action == Action::SetComment ? new ui::MultiLineInput(form) : nullptr;
    if (comment) {
        comment->setObjectName("tablespaceComment");
        comment->setPlainText(node.comment);
        comment->setMaximumHeight(105);
        fields->addRow("注释", comment);
    }
    auto* maxSize = (action == Action::ResizeMaxSize || (create && (family==Family::GBase8a || quesail::hasGaussDatabaseNode(target->driver) || quesail::usesGaussWireCatalog(target->driver))))
        ? input("容量上限", "tablespaceMaxSize", node.tableProperties.value("maxSize").toString()) : nullptr;
    if (maxSize) maxSize->setPlaceholderText(family==Family::GBase8a?"例如 10G":"例如 10GB，留空表示不限");
    if (target->driver==quesail::DatabaseKind::Kingbase && maxSize)
        maxSize->setToolTip("使用 sys_spacequota。由数据库配置决定超限时警告或终止操作。");
    if (target->driver==quesail::DatabaseKind::UxDb && maxSize)
        maxSize->setToolTip("由服务器的 enable_resource_limit 决定是否启用限额检查。");
    auto* db2GrowthEnabled = db2Growth ? new ui::Select(form) : nullptr;
    ui::TextInput* db2Increase = nullptr;
    if (db2GrowthEnabled) {
        db2GrowthEnabled->setObjectName("db2TablespaceAutoResize");
        db2GrowthEnabled->addItems({"请选择", "开启", "关闭"});
        fields->addRow("自动增长", db2GrowthEnabled);
        db2Increase = input("每次增长", "db2TablespaceIncrease");
        db2Increase->setPlaceholderText("例如 64 M 或 20%，留空沿用设置");
        maxSize = input("容量上限", "db2TablespaceMaxSize");
        maxSize->setPlaceholderText("例如 10 G 或 NONE，留空沿用设置");
    }
    auto* planner=action==Action::SetPlannerCost ? new ui::Select(form) : nullptr;
    auto* plannerValue=planner ? input("参数值","tablespacePlannerCost") : nullptr;
    if (action==Action::SetDb2Prefetch) {
        const auto pages = node.tableProperties.value("db2Prefetch").toInt();
        plannerValue = input("预取页数","db2TablespacePrefetch",pages<0 ? QString("AUTOMATIC") : QString::number(pages));
    }
    if (planner) {
        planner->setObjectName("tablespacePlannerOption");
        planner->addItems(quesail::tablespacePlannerOptions(target->driver));
        fields->insertRow(fields->rowCount()-1,"规划参数",planner);
        plannerValue->setPlaceholderText("留空恢复服务器默认值");
        const auto populate=[planner,plannerValue,options=node.tableProperties.value("options").toString()] {
            auto assignments=options;
            assignments.remove('{').remove('}');
            const auto key=planner->currentText()+'=';
            for (const auto& option:assignments.split(','))
                if (option.startsWith(key)) {
                    plannerValue->setText(option.mid(key.size()));
                    return;
                }
            plannerValue->clear();
        };
        connect(planner,qOverload<int>(&QComboBox::currentIndexChanged),&dialog,populate);
        populate();
    }
    const auto placementField=[&](bool readReplica) -> ui::MultiLineInput* {
        const auto edit=readReplica ? Action::SetReadReplicaPlacement : Action::SetReplicaPlacement;
        if (family!=Family::Yugabyte || (!create && action!=edit)) return nullptr;
        auto* input=new ui::MultiLineInput(form);
        const auto key=readReplica ? "readReplicaPlacement" : "replicaPlacement";
        input->setObjectName(readReplica ? "tablespaceReadReplicaPlacement" : "tablespaceReplicaPlacement");
        input->setPlainText(node.tableProperties.value(key).toString());
        input->setMaximumHeight(110);
        input->setPlaceholderText(create ? "可选 JSON" : "留空恢复默认");
        fields->addRow(readReplica ? "只读副本放置" : "主副本放置",input);
        return input;
    };
    auto* placement=placementField(false);
    auto* readPlacement=placementField(true);
    auto* confirmation = drop ? input(dropFile ? "确认文件路径" : "确认名称", "confirmNamespaceDrop") : nullptr;
    if (confirmation)
        confirmation->setPlaceholderText(dropFile ? "输入完整服务器文件路径" : "输入完整表空间名称");
    if (fields->rowCount() == 0)
        form->hide();
    auto* hint = appearance::message({});
    layout->addWidget(hint);

    auto* preview = appearance::sqlPreview(layout, target->driver, "tablespaceSqlPreview");
    auto* feedback = appearance::message({});
    feedback->setObjectName("tablespaceOperationStatus");
    feedback->setStyleSheet("QLabel { color: #a22b2b; }");
    feedback->hide();
    layout->addWidget(feedback);
    auto* buttons = new QDialogButtonBox(&dialog);
    auto* cancel = buttons->addButton("取消", QDialogButtonBox::RejectRole);
    auto* apply = buttons->addButton(title, QDialogButtonBox::AcceptRole);
    apply->setObjectName(drop ? "executeNamespaceDrop" : "executeNamespaceCreate");
    apply->setAutoDefault(false);
    layout->addWidget(buttons);

    quesail::TablespaceRequest request;
    request.action = action;
    const auto rebuild = [&] {
        feedback->hide();
        request.name = destination ? destination->currentData().toString() : name ? name->text().trimmed() : QString{};
        request.location = location ? location->text().trimmed() : QString{};
        request.segmentLocations = segmentLocations ? segmentLocations->toPlainText() : QString{};
        request.newFilePath = newFilePath ? newFilePath->text().trimmed() : QString{};
        request.fileLimit = fileLimit ? fileLimit->value() : 0;
        request.owner = owner ? owner->text().trimmed() : QString{};
        request.comment = comment ? comment->toPlainText() : QString{};
        request.plannerOption = planner ? planner->currentText() : QString{};
        request.plannerValue = plannerValue ? plannerValue->text() : QString{};
        request.maxSize = maxSize ? maxSize->text() : QString{};
        if (db2GrowthEnabled) {
            request.autoExtend = db2GrowthEnabled->currentIndex() == 1;
            request.db2IncreaseSize = request.autoExtend ? db2Increase->text() : QString{};
            if (!request.autoExtend) request.maxSize.clear();
            db2Increase->setEnabled(request.autoExtend);
            maxSize->setEnabled(request.autoExtend);
            if (db2GrowthEnabled->currentIndex() == 0) {
                preview->clear();
                preview->setPlaceholderText("请选择开启或关闭。");
                apply->setEnabled(false);
                return;
            }
        }
        request.replicaPlacement = placement ? placement->toPlainText() : QString{};
        request.readReplicaPlacement = readPlacement ? readPlacement->toPlainText() : QString{};
        request.encryption = encryption ? encryption->currentData().toString() : QString{};
        request.confirmation = confirmation ? confirmation->text() : QString{};
        request.enableSetting = logging && logging->isChecked();
        if (segment) {
            const auto selected = segment->currentData().toMap();
            request.indexStorageKind = static_cast<quesail::IndexStorageKind>(selected.value("kind").toInt());
            request.indexIdentity = selected.value("identity").toString();
            request.indexSegment = selected.value("name").toString();
            request.expectedIndexTablespace = selected.value("space").toString();
            request.indexDefinition = selected.value("definition").toString();
        }
        request.sizeMiB = size ? size->value() : 64;
        request.temporary = type && (family == Family::Oracle || family == Family::YashanDb) && type->currentIndex() == 1;
        if (type && family == Family::Db2) {
            using Type = quesail::Db2TablespaceType;
            request.db2Type = type->currentIndex() == 1 ? Type::Large
                : type->currentIndex() == 2 ? Type::UserTemporary : Type::Regular;
        }
        request.bigfile = bigfile && bigfile->isChecked();
        request.relative = relative && relative->isChecked();
        const auto fileInfo = file ? file->currentData().toMap() : QVariantMap{};
        bool growthChanged = true;
        if (file) {
            request.location = fileInfo.value("path").toString();
            request.fileIdentity = fileInfo.value("identity").toString();
            const bool selected = !request.fileIdentity.isEmpty();
            if (configureGrowth) {
                request.autoExtend = autoExtend->isChecked();
                request.growthStepKiB = step->value() * stepUnitKiB;
                request.growthLimitMiB = limit->value();
                autoExtend->setEnabled(selected);
                step->setEnabled(selected && request.autoExtend);
                limit->setEnabled(selected && request.autoExtend);
                growthChanged = request.autoExtend != fileInfo.value("autoExtend").toBool() ||
                    (request.autoExtend && (request.growthStepKiB != fileInfo.value("stepKiB").toInt() ||
                        qint64(request.growthLimitMiB) * 1048576 != fileInfo.value("limitBytes").toLongLong()));
            } else if (resizeFile) {
                size->setEnabled(selected);
                growthChanged = qint64(request.sizeMiB) * 1048576 != fileInfo.value("sizeBytes").toLongLong();
            }
        }
        hint->setText(yugabyteDefault ? QString("为后续 YSQL 会话设置默认放置，已有对象保留当前放置。") :
            family==Family::Yugabyte && (placement || readPlacement || moveIndex) ?
            QString("副本放置变更由服务器在后台执行。") :
            operationHint(family, target->driver, action, request.temporary, request.relative));
        hint->setVisible(!hint->text().isEmpty());
        try {
            preview->setPlainText(quesail::tablespaceSql(*target, node, request) + ";");
            const bool changed = (action != Action::Rename || request.name != node.object) &&
                (action != Action::SetOwner || request.owner != node.tableProperties["owner"].toString()) &&
                (action != Action::SetComment || request.comment != node.comment) &&
                (!fileLimit || request.fileLimit != node.tableProperties.value("fileLimit").toInt()) &&
                (!autoExtendSize || qint64(request.sizeMiB) * 1048576 != node.tableProperties.value("autoExtendBytes").toLongLong()) &&
                (!setLogging || request.enableSetting != oldLogging);
            apply->setEnabled(changed && growthChanged && (!confirmation ||
                request.confirmation == (dropFile ? request.location : byName ? request.name : node.object)));
        } catch (const std::exception& error) {
            preview->clear();
            preview->setPlaceholderText(QString::fromUtf8(error.what()));
            apply->setEnabled(false);
        }
    };
    for (auto* control : {name, owner, location, newFilePath, confirmation, plannerValue, maxSize, db2Increase}) {
        if (control) connect(control, &QLineEdit::textChanged, &dialog, rebuild);
    }
    if (destination) connect(destination, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, rebuild);
    if (planner) connect(planner,qOverload<int>(&QComboBox::currentIndexChanged),&dialog,rebuild);
    if (db2GrowthEnabled) connect(db2GrowthEnabled,qOverload<int>(&QComboBox::currentIndexChanged),&dialog,rebuild);
    if (encryption) connect(encryption, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, rebuild);
    if (comment) connect(comment, &QPlainTextEdit::textChanged, &dialog, rebuild);
    if (segmentLocations) connect(segmentLocations,&QPlainTextEdit::textChanged,&dialog,rebuild);
    if (placement) connect(placement,&QPlainTextEdit::textChanged,&dialog,rebuild);
    if (readPlacement) connect(readPlacement,&QPlainTextEdit::textChanged,&dialog,rebuild);
    if (relative) connect(relative, &QCheckBox::toggled, &dialog, rebuild);
    if (size) connect(size, qOverload<int>(&QSpinBox::valueChanged), &dialog, rebuild);
    if (fileLimit) connect(fileLimit, qOverload<int>(&QSpinBox::valueChanged), &dialog, rebuild);
    if (type) connect(type, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, rebuild);
    if (bigfile) connect(bigfile, &QCheckBox::toggled, &dialog, rebuild);
    if (logging) connect(logging, &QCheckBox::toggled, &dialog, rebuild);
    connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    const auto requestId = QUuid::createUuid().toString(QUuid::Id128);
    connect(apply, &QPushButton::clicked, &dialog, [&] {
        if (!service_.changeTablespace(*target, node, request, requestId)) {
            feedback->setText("请等待当前数据库操作完成。");
            feedback->show();
            return;
        }
        dialog.setRunning(true);
        apply->setEnabled(false);
        cancel->setEnabled(false);
        form->setEnabled(false);
        feedback->hide();
        status_->setText("正在执行表空间操作…");
        refreshWorkspaceActivity();
    });
    bool refresh = false;
    connect(&service_, &quesail::QueryService::objectChangeCompleted, &dialog,
            [&](const QString& done, const quesail::CatalogObjectChangeResult& result) {
        if (done != requestId) return;
        dialog.setRunning(false);
        refreshWorkspaceActivity();
        refresh = result.applied || result.cancelled;
        if (result.applied) {
            if (action == Action::DropWithContents)
                for (int i = 0; i < tabs_->count(); ++i)
                    if (auto* pane = qobject_cast<DataPane*>(tabs_->widget(i)); pane && pane->profileId == id)
                        pane->preventEditingAfterSchemaChange();
            status_->setText(result.diagnostics.isEmpty() ? title+"完成" : result.diagnostics);
            dialog.accept();
            return;
        }
        form->setEnabled(true);
        cancel->setEnabled(true);
        rebuild();
        feedback->setText(result.cancelled ? QString("操作已停止，请刷新目录确认表空间状态。") : result.error);
        feedback->show();
        status_->setText(result.cancelled ? "表空间操作已停止" : "表空间操作失败");
    });
    rebuild();
    QStringList indexTargets;
    if (file || defaultSpace || moveIndex) {
        const auto updateIndexDestinations = [&] {
            const auto selection = segment->currentData().toMap();
            const auto current = selection.value("space").toString();
            const QSignalBlocker block(destination);
            destination->clear();
            destination->addItem("选择目标表空间");
            if (!selection.isEmpty()) {
                for (const auto& space : indexTargets)
                    if (space != current) destination->addItem(space, space);
            }
            destination->setEnabled(destination->count() > 1);
            rebuild();
        };
        if (segment) connect(segment, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, updateIndexDestinations);
        const auto refreshFile = [&] {
            const auto info = file->currentData().toMap();
            constexpr qint64 miB = 1048576;
            const auto sizeMiB = (info.value("sizeBytes").toLongLong() + miB - 1) / miB;
            if (configureGrowth) {
                const QSignalBlocker extendSignal(autoExtend), stepSignal(step), limitSignal(limit);
                const auto currentLimit = info.value("limitBytes").toLongLong() / miB;
                const auto currentStep = info.value("stepKiB").toInt() / stepUnitKiB;
                step->setValue(currentStep > 0 ? currentStep : 1024 / stepUnitKiB);
                limit->setMinimum(int(std::clamp<qint64>(sizeMiB, 1, limit->maximum())));
                limit->setValue(int(std::clamp<qint64>(currentLimit > 0 ? currentLimit : sizeMiB + 64,
                    limit->minimum(), limit->maximum())));
                autoExtend->setChecked(info.value("autoExtend").toBool());
            } else if (resizeFile) {
                const QSignalBlocker sizeSignal(size);
                size->setValue(int(std::clamp<qint64>(sizeMiB, 1, size->maximum())));
            }
            if (dropFile) {
                const QSignalBlocker confirmationSignal(confirmation);
                confirmation->clear();
            }
            rebuild();
        };
        if (file) {
            connect(file, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, refreshFile);
        }
        if (configureGrowth) {
            connect(autoExtend, &QCheckBox::toggled, &dialog, rebuild);
            connect(step, qOverload<int>(&QSpinBox::valueChanged), &dialog, rebuild);
            connect(limit, qOverload<int>(&QSpinBox::valueChanged), &dialog, rebuild);
        }
        const auto detailsId = QUuid::createUuid().toString(QUuid::Id128);
        connect(&service_, &quesail::QueryService::objectDetailsCompleted, &dialog,
                [&, detailsId, refreshFile, updateIndexDestinations](const QString& done, const quesail::CatalogObjectDetails& result) {
            if (done != detailsId) return;
            if (defaultSpace) {
                request.expectedDefault = result.settings.value("databaseDefault").toString();
                request.expectedDatabase = result.settings.value("databaseIdentity").toString();
                defaultSpace->setText(request.expectedDefault.isEmpty()
                    ? (oceanBaseDefault && !request.expectedDatabase.isEmpty() ? "继承租户默认表空间" : "无法读取")
                    : request.expectedDefault);
                if (oceanBaseDefault && !request.expectedDatabase.isEmpty()) name->setText(request.expectedDefault);
                if (destination) {
                    const auto spaces = result.settings.value("databaseTablespaces").toStringList();
                    const QSignalBlocker block(destination);
                    destination->clear();
                    destination->addItem("选择目标表空间");
                    for (const auto& space : spaces)
                        if (space != request.expectedDefault) destination->addItem(space, space);
                    destination->setEnabled(destination->count() > 1 && !request.expectedDatabase.isEmpty());
                }
                rebuild();
            }
            if (segment) {
                request.indexOwner = result.settings.value("owner").toString();
                indexTargets = result.settings.value("databaseTablespaces").toStringList();
                const QSignalBlocker block(segment);
                segment->clear();
                const auto choices = result.settings.value("indexSegments").toList();
                for (const auto& choice : choices) {
                    const auto info = choice.toMap();
                    const auto name = info.value("name").toString();
                    const auto parent = info.value("parent").toString();
                    const auto label = name.isEmpty() ? QString("整个索引") : parent.isEmpty() ? name : parent + " / " + name;
                    segment->addItem(label + " · " + info.value("space").toString(), info);
                }
                if (choices.isEmpty()) segment->addItem("没有可移动的索引段");
                segment->setEnabled(choices.size() > 1);
                updateIndexDestinations();
            }
            if (file) {
                const auto choices = result.settings.value("files").toList();
                const QSignalBlocker block(file);
                file->clear();
                file->addItem(choices.isEmpty() ? "没有可用数据文件" : "选择要设置的数据文件");
                for (const auto& choice : choices) {
                    const auto info = choice.toMap();
                    file->addItem(info.value("path").toString(), info);
                }
                file->setEnabled(!choices.isEmpty());
            }
            if (file) refreshFile();
            const auto message = result.error.isEmpty() ? result.warning : result.error;
            if (!message.isEmpty()) {
                feedback->setText(message);
                feedback->show();
            }
        });
        const auto detailsProfile = moveDatabase ? quesail::databaseTablespaceAdmin(*target, node) : *target;
        if (!service_.objectDetails(detailsProfile, node, detailsId, moveIndex)) {
            if (destination) destination->setItemText(0, "未能读取表空间");
            if (file) file->setItemText(0, "未能读取数据文件");
            if (defaultSpace) defaultSpace->setText("无法读取");
            feedback->setText("请等待当前数据库操作完成后重试。");
            feedback->show();
        }
    }
    if (name) name->selectAll();
    dialog.exec();
    if (refresh) {
        QTimer::singleShot(0, this, [this, id, node, action] {
            if (action == Action::DropWithContents || node.kind == "database")
                navigation_->queueRefresh(id);
            else if (action == Action::MoveIndex)
                navigation_->refreshFolder(id, node, "indexes");
            else
                navigation_->refreshFolder(id, node, "tablespaces");
        });
    }
}

void MainWindow::db2TableMoveDialog(const QString& id, const quesail::CatalogNode& node) {
    if (service_.busy()) return;
    const auto target = databaseToolProfile(id, node);
    if (!target || target->http.enabled || !quesail::supportsDb2TableMove(target->driver, node)) return;

    const auto activeDraft = [&] {
        if (querySessions_->hasActiveTransaction(id, &target->database)) return true;
        for (int i = 0; i < tabs_->count(); ++i) {
            auto* pane = tabs_->widget(i);
            if (const auto* data = qobject_cast<DataPane*>(pane); data && data->matchesTable(id, node) && data->dirty())
                return true;
            if (const auto* table = qobject_cast<TablePane*>(pane); table && table->matchesTable(id, node) && table->dirty())
                return true;
        }
        return false;
    };
    const auto qualified = quesail::quoteIdentifier(node.schema, target->driver) + '.' +
        quesail::quoteIdentifier(node.object, target->driver);
    TablespaceDialog dialog(this);
    dialog.setObjectName("db2TableMoveDialog");
    dialog.setProperty("databaseAction", true);
    dialog.setWindowTitle("迁移表空间");
    dialog.resize(690, 640);
    auto* layout = appearance::layout(dialog, "迁移表空间", target->name + " / " + qualified);
    auto* fields = ui::connectionForm::section(layout, "目标表空间", "sliders-horizontal");
    fields->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    auto* form = fields->parentWidget();
    const std::array<QString, 3> labels{"表数据", "索引", "长数据和 LOB"};
    const std::array<const char*, 3> names{"db2MoveDataSpace", "db2MoveIndexSpace", "db2MoveLongSpace"};
    std::array<ui::Select*, 3> selections;
    for (size_t i = 0; i < selections.size(); ++i) {
        auto* select = selections[i] = new ui::Select(form);
        select->setObjectName(names[i]);
        select->setMinimumContentsLength(12);
        select->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        fields->addRow(labels[i], select);
    }
    auto* keep = new ui::CheckBox("保留原表副本", form);
    keep->setChecked(true);
    fields->addRow({}, keep);
    auto* confirm = new ui::TextInput(form);
    confirm->setObjectName("db2TableMoveConfirmation");
    confirm->setProperty("databaseActionInput", true);
    confirm->setPlaceholderText("输入表名 " + node.object);
    fields->addRow("确认表名", confirm);

    auto* hint = appearance::message({}, "databaseActionWarningText");
    layout->addWidget(hint);
    auto* preview = appearance::sqlPreview(layout, target->driver, "db2TableMovePreview");
    auto* feedback = appearance::message({});
    feedback->setObjectName("db2TableMoveFeedback");
    layout->addWidget(feedback);
    auto* buttons = new QDialogButtonBox(&dialog);
    auto* refresh = buttons->addButton("重新读取状态", QDialogButtonBox::ActionRole);
    auto* close = buttons->addButton("关闭", QDialogButtonBox::RejectRole);
    auto* apply = buttons->addButton("迁移表空间", QDialogButtonBox::AcceptRole);
    apply->setObjectName("executeNamespaceCreate");
    apply->setAutoDefault(false);
    layout->addWidget(buttons);

    quesail::Db2TableMoveState state;
    quesail::Db2TableMoveRequest request;
    const auto readId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto moveId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    bool working = false;
    const auto report = [&](const QString& message, bool error = false) {
        feedback->setStyleSheet(error ? "QLabel { color: #a22b2b; }" : QString{});
        feedback->setText(message);
        feedback->setVisible(!message.isEmpty());
    };
    const auto rebuild = [&] {
        const auto selected = [&](size_t i) {
            return state.destinations.value(selections[i]->currentData().toInt());
        };
        const bool available = !working && !target->readOnly && !state.destinations.isEmpty() && state.error.isEmpty();
        for (auto* select : selections) select->setEnabled(available);
        keep->setEnabled(available);
        confirm->setEnabled(available);
        refresh->setEnabled(!working);
        request = {state.placement, selected(0), selected(1), selected(2), keep->isChecked()};
        QString sql;
        if (available) {
            try { sql = quesail::db2TableMoveSql(*target, node, request); }
            catch (const std::exception&) {}
        }
        preview->setPlainText(sql);
        const auto guidance = keep->isChecked() ? QString("Db2 会将原表改名后保留。") : QString("迁移成功后，Db2 会删除原表副本。");
        hint->setText("切换时表可能短暂锁定，迁移需要额外磁盘空间。" + guidance);
        apply->setEnabled(!sql.isEmpty() && confirm->text() == node.object);
    };
    const auto load = [&] {
        if (!service_.db2TableMoveState(*target, node, readId)) {
            report("存在正在执行的操作，请稍后重新读取。", true);
            return;
        }
        working = true;
        rebuild();
        report("正在读取表空间和 Db2 迁移状态…");
    };
    for (auto* select : selections)
        connect(select, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, rebuild);
    connect(confirm, &QLineEdit::textChanged, &dialog, rebuild);
    connect(keep, &QCheckBox::toggled, &dialog, rebuild);
    connect(close, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(refresh, &QPushButton::clicked, &dialog, load);
    connect(&service_, &quesail::QueryService::db2TableMoveStateCompleted, &dialog,
        [&](const QString& requestId, quesail::Db2TableMoveState current) {
            if (requestId != readId) return;
            state = std::move(current);
            working = false;
            const std::array<QString, 3> currentNames{state.placement.data, state.placement.indexes, state.placement.longData};
            for (size_t i = 0; i < selections.size(); ++i) {
                const QSignalBlocker hold(selections[i]);
                selections[i]->clear();
                selections[i]->addItem(currentNames[i].isEmpty() ? QString("选择表空间") : "当前位置  " + currentNames[i], -1);
                for (int j = 0; j < state.destinations.size(); ++j) {
                    const auto& space = state.destinations[j];
                    const bool currentLocation = space.object == currentNames[i];
                    selections[i]->addItem(currentLocation ? space.object + "（当前）" : space.object, j);
                    if (currentLocation) selections[i]->setCurrentIndex(selections[i]->count() - 1);
                }
            }
            confirm->clear();
            rebuild();
            QStringList messages;
            if (!state.error.isEmpty()) messages << state.error;
            if (!state.unavailable.isEmpty()) messages << state.unavailable;
            if (!state.status.isEmpty()) messages << "Db2 迁移状态  " + state.status;
            if (!state.original.isEmpty()) messages << "原表副本  " + state.original;
            if (target->readOnly) messages << "此连接为只读连接，可查看迁移状态。";
            if (state.destinations.isEmpty() && messages.isEmpty()) messages << "未找到可用的目标表空间。";
            report(messages.join('\n'), !state.error.isEmpty() || !state.unavailable.isEmpty());
        });
    connect(apply, &QPushButton::clicked, &dialog, [&] {
        if (!apply->isEnabled()) return;
        if (activeDraft()) {
            report("请先结束此数据库的活动事务，并处理此表的待保存修改。", true);
            return;
        }
        if (!service_.changeDb2TablePlacement(*target, node, request, moveId)) {
            report("存在正在执行的操作，请稍后重试。", true);
            return;
        }
        dialog.setRunning(true);
        close->setEnabled(false);
        working = true;
        rebuild();
        report("Db2 正在迁移数据。迁移耗时取决于数据量和当前负载。");
    });
    connect(&service_, &quesail::QueryService::db2TableMoveCompleted, &dialog,
        [&](const QString& requestId, const quesail::Db2TableMoveResult& result) {
            if (requestId != moveId) return;
            dialog.setRunning(false);
            close->setEnabled(true);
            working = false;
            state.destinations.clear();
            rebuild();
            const auto outcome = result.original.isEmpty() ? QString("迁移完成。")
                : "迁移完成，保留的原表为 " + result.original + "。";
            report(result.applied ? outcome : result.error, !result.applied);
            if (!result.submitted) return;
            QTimer::singleShot(0, this, [this, id, node] {
                navigation_->refreshFolder(id, node, "tables");
                for (int i = 0; i < tabs_->count(); ++i) {
                    auto* pane = tabs_->widget(i);
                    if (auto* data = qobject_cast<DataPane*>(pane); data && data->matchesTable(id, node) && !data->dirty())
                        data->invalidateTable();
                    if (auto* table = qobject_cast<TablePane*>(pane); table && table->matchesTable(id, node) && !table->dirty())
                        table->invalidateTable();
                }
            });
        });
    load();
    dialog.exec();
}

void MainWindow::innoDbTablespaceTransportDialog(const QString& id, const quesail::CatalogNode& node) {
    using Transport = quesail::InnoDbTransportAction;
    if (service_.busy()) return;
    const auto target = databaseToolProfile(id, node);
    if (!target || target->readOnly || target->http.enabled ||
        !quesail::supportsInnoDbTablespaceTransport(target->driver, node))
        return;

    const auto qualified = quesail::tableQualifiedName(*target, node);
    const auto activeDraft = [&] {
        return hasTableDataDraft(id, node) || querySessions_->hasActiveTransaction(id, &target->database);
    };
    TablespaceDialog dialog(this);
    dialog.setObjectName("innoDbTablespaceTransportDialog");
    dialog.setProperty("databaseAction", true);
    dialog.setWindowTitle("迁移独立表空间");
    dialog.resize(690, 460);
    auto* outer = appearance::layout(dialog, dialog.windowTitle(), target->name + " / " + qualified, "database");
    auto* fields = ui::connectionForm::section(outer, "表空间状态", "sliders-horizontal");
    auto* stateLabel = appearance::message("正在读取…");
    auto* pathLabel = appearance::message({});
    fields->addRow("状态", stateLabel);
    fields->addRow("数据文件", pathLabel);
    const auto guide = appearance::panel(outer, "databaseActionWarning");
    auto* hint = appearance::message({}, "databaseActionWarningText");
    guide->addWidget(hint);
    auto* confirm = new ui::TextInput;
    confirm->setObjectName("confirmInnoDbTablespaceDiscard");
    confirm->setProperty("databaseActionInput", true);
    confirm->setAccessibleName("确认丢弃的表");
    confirm->setPlaceholderText("输入 " + qualified + " 以确认丢弃");
    guide->addWidget(confirm);
    auto* staged = new ui::CheckBox("已将兼容的导出文件放入目标数据库目录");
    staged->setObjectName("confirmInnoDbTablespaceStaging");
    guide->addWidget(staged);

    auto* preview = appearance::sqlPreview(outer, target->driver, "innoDbTablespaceTransportSql");
    auto* feedback = appearance::message({});
    feedback->setObjectName("innoDbTablespaceTransportStatus");
    outer->addWidget(feedback);

    auto* buttons = new QDialogButtonBox(&dialog);
    auto* refresh = buttons->addButton("重新读取", QDialogButtonBox::ActionRole);
    auto* close = buttons->addButton("关闭", QDialogButtonBox::RejectRole);
    auto* apply = buttons->addButton("执行", QDialogButtonBox::AcceptRole);
    apply->setAutoDefault(false);
    apply->setObjectName("executeInnoDbTablespaceTransport");
    outer->addWidget(buttons);

    const auto readId = QUuid::createUuid().toString();
    const auto applyId = QUuid::createUuid().toString();
    quesail::InnoDbTransportState state;
    bool working = false;
    auto action = Transport::Discard;
    const auto report = [&](const QString& message, bool error = false) {
        feedback->setText(message);
        feedback->setStyleSheet(error ? "color: #a22b2b;" : "color: #355875;");
        feedback->setVisible(!message.isEmpty());
    };
    const auto updateApply = [&] {
        const bool confirmed = state.discarded ? staged->isChecked() : confirm->text() == qualified;
        apply->setEnabled(!working && !state.tableId.isEmpty() && confirmed);
    };
    const auto render = [&] {
        const bool available = !state.tableId.isEmpty();
        action = state.discarded ? Transport::Import : Transport::Discard;
        stateLabel->setText(working ? "处理中…" : !available ? "待确认" : state.discarded ? "已丢弃" : "可用");
        pathLabel->setText(state.file.isEmpty() ? QString("—") : state.file);
        guide->parentWidget()->setVisible(available);
        confirm->setVisible(!state.discarded);
        staged->setVisible(state.discarded);
        hint->setText(state.discarded
            ? "请先从结构、引擎版本和页大小兼容的源表导出表空间，在服务端放置对应的 .ibd 与 .cfg 文件。"
              "加密表空间须按服务端要求同时放置密钥传输文件。"
            : "丢弃会移除此表的数据文件，表定义会保留。请先备份原有数据。执行需要表级锁，可能等待其他会话结束。");
        preview->setPlainText(available ? quesail::innoDbTransportSql(*target, node, action) + ";" : QString{});
        apply->setText(state.discarded ? "导入表空间" : "丢弃表空间");
        apply->setIcon(ui::quickActionIcon(state.discarded ? ui::QuickActionIcon::Import : ui::QuickActionIcon::Remove, false));
        refresh->setEnabled(!working);
        confirm->setEnabled(!working);
        staged->setEnabled(!working);
        updateApply();
    };
    const auto load = [&] {
        if (!service_.inspectInnoDbTransport(*target, node, readId)) {
            report("存在正在执行的操作，请稍后重新读取。", true);
            return;
        }
        working = true;
        state = {};
        confirm->clear();
        staged->setChecked(false);
        report("正在读取 InnoDB 目录…");
        render();
    };
    connect(close, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(refresh, &QPushButton::clicked, &dialog, load);
    connect(confirm, &QLineEdit::textChanged, &dialog, updateApply);
    connect(staged, &QCheckBox::toggled, &dialog, updateApply);
    connect(&service_, &quesail::QueryService::innoDbTransportInspected, &dialog,
        [&](const QString& requestId, quesail::InnoDbTransportState current) {
            if (requestId != readId) return;
            state = std::move(current);
            working = false;
            render();
            report(state.error.isEmpty() ? state.unavailable : state.error, true);
        });
    connect(apply, &QPushButton::clicked, &dialog, [&] {
        if (!apply->isEnabled()) return;
        if (activeDraft()) {
            report("请先结束此数据库的活动事务，并处理该表的数据草稿。", true);
            return;
        }
        if (!service_.changeInnoDbTransport(*target, node, action, state, applyId)) {
            report("存在正在执行的操作，请稍后重试。", true);
            return;
        }
        dialog.setRunning(true);
        close->setEnabled(false);
        working = true;
        render();
        report("正在等待 InnoDB 执行操作…");
    });
    connect(&service_, &quesail::QueryService::innoDbTransportCompleted, &dialog,
        [&](const QString& requestId, const quesail::InnoDbTransportResult& result) {
            if (requestId != applyId) return;
            const bool imported = action == Transport::Import;
            state = {};
            working = false;
            dialog.setRunning(false);
            close->setEnabled(true);
            render();
            report(result.applied ? (imported ? "表空间已导入，服务器已确认表可读取。"
                : "表空间已丢弃。准备好导出文件后可重新读取并导入。") : result.error, !result.applied);
            if (result.submitted) handleTableStructureSaved(id, node);
        });
    load();
    dialog.exec();
}
