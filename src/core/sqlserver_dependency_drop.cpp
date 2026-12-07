#include "quesail/sqlserver_dependency_drop.hpp"
#include "quesail/database_tools.hpp"

#include <algorithm>
#include <QHash>
#include <QSet>
#include <QVersionNumber>

namespace quesail {
namespace {
constexpr auto driver = DatabaseKind::SQLServer;

[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString quote(const QString& value) {
    if (value.trimmed().isEmpty() || value.size()>128 ||
        std::any_of(value.cbegin(),value.cend(),[](QChar c) { return c.unicode()<32 || c.unicode()==127; }))
        fail("对象名称无效。");
    return quoteIdentifier(value,driver);
}

QString qualified(const QString& schema, const QString& object) {
    return quote(schema) + '.' + quote(object);
}

struct Object {
    int id = 0;
    QString schema, name, type;
};
QString drop(const Object& object) {
    static const QHash<QString,QString> types{{"U","TABLE"},{"V","VIEW"},{"P","PROCEDURE"},{"FN","FUNCTION"},
        {"TF","FUNCTION"},{"IF","FUNCTION"},{"SO","SEQUENCE"},{"SN","SYNONYM"}};
    const auto keyword=types.value(object.type);
    if (keyword.isEmpty()) fail("此范围包含需要通过原生工具管理的对象：" + qualified(object.schema,object.name));
    return "DROP " + keyword + ' ' + qualified(object.schema,object.name);
}

bool protectedOwner(const QString& schema) {
    return QStringList{"sys","INFORMATION_SCHEMA","guest"}.contains(schema,Qt::CaseInsensitive);
}

QueryResult read(Database& db, const QString& statement, const Cancellation& cancel,
                 const QVector<QVariant>& params={}, int limit=4096) {
    if (cancel->load()) fail("操作已停止。");
    const QueryLimits limits{limit,4*1024*1024,4096};
    const auto result=params.isEmpty() ? db.execute(statement,limits,cancel) :
        db.executeBound(statement,params,limits,cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("依赖目录超过完整读取上限。");
    return result;
}
}

QString sqlServerCascadePreview(const ConnectionProfile& profile, const CatalogNode& node) {
    if (profile.driver!=driver || profile.readOnly || profile.http.enabled ||
        (node.database.isEmpty() && profile.database.isEmpty()) ||
        protectedOwner(node.schema) || isSystemCatalogNode(driver,node))
        fail("请选择可写的 SQL Server 用户对象。");
    if (node.kind=="schema") {
        if (node.schema.compare("dbo",Qt::CaseInsensitive)==0 || node.schema.startsWith("db_",Qt::CaseInsensitive))
            fail("请选择可删除的用户 Schema。");
        return "-- 在事务中核对并删除此 Schema 内的对象。存在外部依赖时取消。\nDROP SCHEMA " + quote(node.schema);
    }
    if (node.kind=="table")
        return "-- 在事务中删除引用此表的外键，然后删除表。引用表及其记录保留。\nDROP TABLE " +
               qualified(node.schema,node.object);
    if (node.kind=="sequence")
        return "-- 在事务中移除引用此序列的列 DEFAULT 约束，然后删除序列。\nDROP SEQUENCE " +
               qualified(node.schema,node.object);
    fail("此对象没有级联删除操作。");
}

QStringList sqlServerCascadeStatements(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                                       const Cancellation& cancel) {
    sqlServerCascadePreview(profile,node);
    const auto environment=read(db,"SELECT DB_NAME(),HAS_PERMS_BY_NAME(DB_NAME(),'DATABASE','VIEW DEFINITION')",
                                cancel,{},2);
    const auto database=node.database.isEmpty()?profile.database:node.database;
    if (environment.rows.size()!=1 || environment.rows.front().value(0).toString()!=database ||
        !environment.rows.front().value(1).toBool())
        fail("需要在目标数据库中具有 VIEW DEFINITION 权限，以读取完整依赖。");

    if (node.kind=="schema") {
        const auto owner=read(db,"SELECT name FROM sys.schemas WHERE name=? AND schema_id>4 AND schema_id<16384",
                              cancel,{node.schema},2);
        if (owner.rows.size()!=1 || owner.rows.front().value(0).toString()!=node.schema)
            fail("Schema 已变化，请刷新目录。");
        const auto types=read(db,"SELECT name FROM sys.types WHERE schema_id=SCHEMA_ID(?) AND is_user_defined=1",
                              cancel,{node.schema});
        if (!types.rows.isEmpty()) fail("此 Schema 包含用户定义类型，请先单独处理。");
    }
    const bool schema=node.kind=="schema";
    const QString type=node.kind=="table"?"U":"SO";
    const auto rows=read(db,"SELECT o.object_id,s.name,o.name,o.type FROM sys.objects o "
        "JOIN sys.schemas s ON s.schema_id=o.schema_id WHERE s.name=? AND o.is_ms_shipped=0 "
        "AND o.parent_object_id=0" + QString(schema ? "" : " AND o.name=? AND o.type=?") + " ORDER BY o.object_id",
        cancel,schema ? QVector<QVariant>{node.schema} : QVector<QVariant>{node.schema,node.object,type});
    QHash<int,Object> targets;
    QVector<int> ids;
    for (const auto& row : rows.rows) {
        Object object{row.value(0).toInt(),row.value(1).toString(),row.value(2).toString(),row.value(3).toString().trimmed()};
        if (object.id<=0 || object.schema!=node.schema || (!schema && object.name!=node.object))
            fail("无法确认目标对象。");
        drop(object);
        targets.insert(object.id,object);
        ids << object.id;
    }
    if (!schema && (ids.size()!=1 || (!node.key.isEmpty() && node.key!=QString::number(ids.front()))))
        fail("对象已变化，请刷新目录。");
    if (ids.isEmpty()) return {"DROP SCHEMA " + quote(node.schema)};
    QStringList idText;
    for (auto id : ids) idText << QString::number(id);
    const auto targetIds=idText.join(',');

    // Temporal and ledger tables own server-managed companion objects.
    const auto version=QVersionNumber::fromString(db.serverVersion());
    if (version>=QVersionNumber(13)) {
        const auto managed=read(db,"SELECT name FROM sys.tables WHERE object_id IN (" + targetIds +
            ") AND (temporal_type<>0 OR is_memory_optimized=1 OR is_filetable=1" +
            QString(version>=QVersionNumber(16) ? " OR ledger_type<>0" : "") + ")",cancel);
        if (!managed.rows.isEmpty()) fail("请通过原生流程管理时态表、账本表、内存优化表或 FileTable。");
    }
    const auto foreign=read(db,"SELECT f.object_id,s.name,t.name,f.name,f.parent_object_id "
        "FROM sys.foreign_keys f JOIN sys.tables t ON t.object_id=f.parent_object_id "
        "JOIN sys.schemas s ON s.schema_id=t.schema_id WHERE f.referenced_object_id IN (" + targetIds +
        ") ORDER BY s.name,t.name,f.name",cancel);
    QStringList statements;
    QSet<int> removedConstraints;
    for (const auto& row : foreign.rows) {
        const auto owner=row.value(1).toString();
        if (protectedOwner(owner) || (schema && !targets.contains(row.value(4).toInt())))
            fail("范围外的外键依赖必须先单独处理：" + qualified(owner,row.value(2).toString()));
        statements << "ALTER TABLE " + qualified(owner,row.value(2).toString()) + " DROP CONSTRAINT " +
            quote(row.value(3).toString());
        removedConstraints << row.value(0).toInt();
    }
    const auto defaults=read(db,"SELECT d.object_id,s.name,t.name,d.name,d.parent_object_id "
        "FROM sys.default_constraints d JOIN sys.sql_expression_dependencies e ON e.referencing_id=d.object_id "
        "JOIN sys.tables t ON t.object_id=d.parent_object_id JOIN sys.schemas s ON s.schema_id=t.schema_id "
        "WHERE e.referenced_id IN (" + targetIds + ") ORDER BY s.name,t.name,d.name",cancel);
    for (const auto& row : defaults.rows) {
        const auto id=row.value(0).toInt();
        if (removedConstraints.contains(id)) continue;
        const auto owner=row.value(1).toString();
        if (node.kind=="table" || protectedOwner(owner) || (schema && !targets.contains(row.value(4).toInt())))
            fail("范围外的默认值依赖必须先单独处理：" + qualified(owner,row.value(2).toString()));
        statements << "ALTER TABLE " + qualified(owner,row.value(2).toString()) + " DROP CONSTRAINT " +
            quote(row.value(3).toString());
        removedConstraints << id;
    }

    const auto deps=read(db,"SELECT e.referenced_id,o.object_id,o.parent_object_id,s.name,o.name "
        "FROM sys.sql_expression_dependencies e JOIN sys.objects o ON o.object_id=e.referencing_id "
        "JOIN sys.schemas s ON s.schema_id=o.schema_id WHERE e.referenced_id IN (" + targetIds +
        ") ORDER BY o.object_id,e.referenced_id",cancel);
    QHash<int,QSet<int>> incoming;
    for (const auto& row : deps.rows) {
        const auto id=row.value(1).toInt();
        if (removedConstraints.contains(id)) continue;
        const auto parent=row.value(2).toInt();
        const auto from=targets.contains(id)?id:parent;
        const auto referenced=row.value(0).toInt();
        if (!targets.contains(from))
            fail("检测到范围外依赖：" + qualified(row.value(3).toString(),row.value(4).toString()));
        if (referenced!=from) incoming[referenced].insert(from);
    }
    QSet<int> removed;
    while (removed.size()<ids.size()) {
        const auto before=removed.size();
        for (auto id : ids) {
            if (!removed.contains(id) && (incoming.value(id)-removed).isEmpty()) {
                statements << drop(targets.value(id));
                removed << id;
            }
        }
        if (before==removed.size()) fail("对象之间有循环依赖，请先解除循环。");
    }
    if (schema) statements << "DROP SCHEMA " + quote(node.schema);
    return statements;
}

void executeSqlServerCascade(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                             const Cancellation& cancel) {
    bool transaction=false,committing=false;
    try {
        read(db,"SET XACT_ABORT ON",cancel);
        read(db,"SET LOCK_TIMEOUT 5000",cancel);
        read(db,"SET TRANSACTION ISOLATION LEVEL SERIALIZABLE",cancel);
        read(db,"BEGIN TRANSACTION",cancel);
        transaction=true;
        const auto statements=sqlServerCascadeStatements(db,profile,node,cancel);
        for (const auto& statement : statements) read(db,statement,cancel);
        committing=true;
        read(db,"COMMIT TRANSACTION",cancel);
    } catch (const std::exception& error) {
        if (transaction) {
            try { read(db,"IF XACT_STATE() <> 0 ROLLBACK TRANSACTION",cancellation()); }
            catch (const std::exception&) {}
        }
        if (committing) fail(QString::fromUtf8(error.what()) + "\n提交状态需刷新目录后核对。");
        throw;
    }
}
}
