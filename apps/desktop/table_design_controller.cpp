#include "table_design_controller.hpp"
#include "table_pane.hpp"
#include "quesail/query_service.hpp"
#include "quesail/database_tools.hpp"
#include "database_job.hpp"

#include "message_dialog.hpp"
#include <QPointer>
#include <QUuid>
#include <utility>

TableDesignController::TableDesignController(TablePane &pane, quesail::QueryService &service,
                                             ResolveProfile resolveProfile,
                                             HasDataDraft hasDataDraft)
    : QObject(&pane), pane_(pane), service_(service),
      resolveProfile_(std::move(resolveProfile)), hasDataDraft_(std::move(hasDataDraft)) {
    pane_.setReferenceLoader([this](QObject* owner, const quesail::CatalogNode& request,
                                   TablePane::ReferenceChoices finish) {
        const QPointer<QObject> editor(owner);
        const auto profile = resolveProfile_();
        if (!editor) return;
        if (!profile) {
            finish({}, "连接不可用");
            return;
        }
        auto target = quesail::scopeDatabase(*profile, request);
        target.advanced.initialSql.clear();
        target.readOnly = target.readOnly || quesail::isFileDatabase(target.driver) ||
            quesail::isMySqlFamily(target.driver) || quesail::usesNativePostgres(target.driver);
        const auto token = quesail::cancellation();
        connect(owner, &QObject::destroyed, this, [token] { token->store(true); });
        runDatabaseJob(owner, [target, request, token] {
            const auto database = quesail::connectDatabase(target);
            if (request.kind.startsWith("tableChoice_")) {
                using K = quesail::DatabaseKind;
                const auto key = request.kind.mid(12);
                QString sql;
                if (key == "engine") sql = "SELECT ENGINE FROM information_schema.ENGINES WHERE SUPPORT IN ('YES','DEFAULT') ORDER BY ENGINE";
                else if (key == "charset") sql = "SHOW CHARACTER SET";
                else if (target.driver == K::SQLServer) sql = "SELECT name FROM sys.fn_helpcollations() ORDER BY name";
                else if (quesail::usesPostgresCompatibleSql(target.driver))
                    sql = "SELECT DISTINCT collname FROM pg_catalog.pg_collation "
                          "WHERE collencoding IN (-1, pg_char_to_encoding(current_setting('server_encoding'))) "
                          "AND pg_collation_is_visible(oid) ORDER BY collname";
                else
                    sql = "SHOW COLLATION";
                const auto rows = database->execute(sql, {12000, 2 * 1024 * 1024, 1024}, token);
                QStringList choices;
                for (const auto& row : rows.rows)
                    if (!row.value(0).toString().isEmpty() &&
                        (request.key.isEmpty() || row.value(1).toString().compare(request.key, Qt::CaseInsensitive)==0))
                        choices << row.value(0).toString();
                choices.removeDuplicates();
                choices.sort(Qt::CaseInsensitive);
                return qMakePair(choices, rows.error);
            }
            const auto result = quesail::loadCatalog(*database, target, request, token);
            QStringList choices;
            for (const auto& node : result.nodes) {
                if (node.kind == "database" || node.kind == "schema" || node.kind == "table" || node.kind == "column")
                    choices << node.name;
                if (node.kind == "tablespace" && node.detail != "TEMPORARY" && node.detail != "UNDO" &&
                    node.detail != "用户临时" && node.detail != "系统临时" &&
                    node.tableProperties.value("status").toString() != "OFFLINE" && node.name != "pg_global" &&
                    (target.driver != quesail::DatabaseKind::PolarDbXStandard || node.detail == "General"))
                    choices << node.name;
            }
            if (request.kind == "tablespaces" && quesail::usesStandardMySqlDialect(target.driver))
                choices << "innodb_file_per_table" << "innodb_system";
            if (request.kind == "tablespaces" && target.driver == quesail::DatabaseKind::PolarDbXStandard)
                choices << "innodb_file_per_table";
            return qMakePair(choices, result.error);
        }, [finish = std::move(finish)](std::optional<QPair<QStringList, QString>> result, const QString& error) {
            if (result) finish(result->first, result->second);
            else finish({}, error);
        });
    });
    connect(&pane_, &TablePane::reloadRequested, this, &TableDesignController::reload);
    connect(&pane_, &TablePane::saveRequested, this, &TableDesignController::save);
    connect(&pane_, &TablePane::stopRequested, this, [this] {
        if (operation_ == Operation::Read)
            service_.cancelRead(requestId_);
        else if (operation_ == Operation::Save)
            service_.cancelOperation();
    });
    connect(&service_, &quesail::QueryService::tableDesignCompleted,
            this, &TableDesignController::complete);
}

void TableDesignController::reload() {
    if (pane_.property("closingWorkspace").toBool() || operation_ != Operation::Idle)
        return;
    if (service_.operationBusy()) {
        emit statusChanged("请等待当前操作完成后重新读取");
        return;
    }
    if (pane_.isLoaded() && pane_.dirty() &&
        quesail::ui::MessageDialog::question(pane_.window(), "重新读取表结构",
                              "丢弃尚未保存的修改并重新读取？",
                              QMessageBox::Discard | QMessageBox::Cancel,
                              QMessageBox::Cancel) != QMessageBox::Discard)
        return;

    const auto profile = resolveProfile_();
    const auto id = QUuid::createUuid().toString(QUuid::Id128);
    if (!profile || !service_.tableDefinition(*profile, pane_.tableNode(), id))
        return;
    pane_.setConnectionProfile(*profile);
    start(Operation::Read, id, "正在读取表结构…");
}

void TableDesignController::save() {
    if (service_.busy() || operation_ != Operation::Idle || !pane_.canSave() ||
        pane_.property("closingWorkspace").toBool())
        return;
    pane_.commitEditor();
    if (hasDataDraft_(pane_.profileId, pane_.tableNode())) {
        quesail::ui::MessageDialog::information(pane_.window(), "未提交的数据",
                                 "请先提交或放弃此表数据页中的修改，再保存表结构。");
        return;
    }
    const auto profile = resolveProfile_();
    const auto id = QUuid::createUuid().toString(QUuid::Id128);
    if (!profile || !service_.saveTable(*profile, pane_.originalDefinition(), pane_.definition(), id))
        return;
    pane_.setConnectionProfile(*profile);
    start(Operation::Save, id, "正在保存表结构…");
}

void TableDesignController::start(Operation operation, const QString &id, const QString &message) {
    operation_ = operation;
    requestId_ = id;
    pane_.setDesignInProgress(true, message);
    emit activityChanged();
    emit statusChanged(message);
}

void TableDesignController::complete(const QString &id, const quesail::TableDesignResult &result) {
    if (operation_ == Operation::Idle || requestId_ != id)
        return;
    const bool saved = operation_ == Operation::Save;
    operation_ = Operation::Idle;
    requestId_.clear();
    pane_.setDesignInProgress(false);
    emit activityChanged();
    const auto detail = pane_.applyDesignResult(result, saved);
    if (result.cancelled || !result.error.isEmpty()) {
        emit statusChanged(result.cancelled ? "表操作已停止" : "表操作失败");
        if (!result.cancelled)
            emit errorOccurred("表操作失败", detail);
    } else {
        emit statusChanged(detail);
    }
    if (saved && (result.partial || (!result.cancelled && result.error.isEmpty())))
        emit structureSaved(pane_.profileId, pane_.tableNode());
    emit operationFinished();
}
