#include "navidog/sqlserver_view_rename.hpp"
#include "navidog/sqlserver_schema_export.hpp"
#include "navidog/source_design.hpp"
#include "navidog/view_design.hpp"
#include "navidog/sql.hpp"

#include <algorithm>

namespace navidog {
namespace {
constexpr auto driver = DatabaseKind::SQLServer;

[[noreturn]] void fail(const QString& error) { throw std::runtime_error(error.toStdString()); }

QueryResult read(Database& database, const QString& statement, const Cancellation& cancel,
                 const QVector<QVariant>& params = {}, int maximumRows = 2048) {
    if (cancel->load()) fail("操作已停止。");
    const QueryLimits limits{maximumRows, 4 * 1024 * 1024, 1048576};
    const auto result = params.isEmpty() ? database.executeDefinition(statement, limits, cancel)
                                        : database.executeBound(statement, params, limits, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("无法完整读取视图或依赖对象。");
    return result;
}

struct State {
    int id;
    QString createdAt, definition;
    bool ansiNulls, quotedIdentifier, indexed;
};

State readView(Database& db, const CatalogNode& view, const Cancellation& cancel) {
    const auto result = read(db,
        "SELECT v.object_id,CONVERT(varchar(30),v.create_date,126),m.definition,m.uses_ansi_nulls,m.uses_quoted_identifier,s.name,v.name,"
        "CASE WHEN EXISTS(SELECT 1 FROM sys.indexes i WHERE i.object_id=v.object_id AND i.index_id>0) THEN 1 ELSE 0 END "
        "FROM sys.views v JOIN sys.schemas s ON s.schema_id=v.schema_id JOIN sys.sql_modules m ON m.object_id=v.object_id "
        "WHERE v.is_ms_shipped=0 AND s.name=? AND v.name=?", cancel, {view.schema, view.object}, 2);
    const auto row = result.rows.value(0);
    if (result.rows.size() != 1 || row.value(0).toString() != view.key ||
        row.value(5).toString() != view.schema || row.value(6).toString() != view.object)
        fail("视图身份已变化，请刷新目录后重新选择。");
    if (row.value(2).toString().trimmed().isEmpty())
        fail("无法读取视图定义，请检查权限和加密状态。");
    return {row[0].toInt(), row[1].toString(), row[2].toString(), row[3].toBool(), row[4].toBool(), row[7].toBool()};
}

void verifyDependents(Database& db, const CatalogNode& view, int id, const Cancellation& cancel) {
    const auto found = read(db,
        "SELECT TOP (1) QUOTENAME(OBJECT_SCHEMA_NAME(d.referencing_id))+N'.'+QUOTENAME(OBJECT_NAME(d.referencing_id)) "
        "FROM sys.sql_expression_dependencies d WHERE d.referencing_id<>? AND "
        "(d.referenced_id=? OR (d.referenced_id IS NULL AND d.referenced_entity_name=? "
        "AND (d.referenced_schema_name IS NULL OR d.referenced_schema_name=?) "
        "AND d.referenced_server_name IS NULL AND (d.referenced_database_name IS NULL OR d.referenced_database_name=DB_NAME()))) "
        "UNION ALL SELECT TOP (1) QUOTENAME(SCHEMA_NAME(s.schema_id))+N'.'+QUOTENAME(s.name) FROM sys.synonyms s "
        "WHERE PARSENAME(s.base_object_name,1)=? AND (PARSENAME(s.base_object_name,2)=? "
        "OR PARSENAME(s.base_object_name,2) IS NULL) AND PARSENAME(s.base_object_name,4) IS NULL "
        "AND (PARSENAME(s.base_object_name,3) IS NULL OR PARSENAME(s.base_object_name,3)=DB_NAME())",
        cancel, {id, id, view.object, view.schema, view.object, view.schema}, 2);
    if (!found.rows.isEmpty())
        fail("对象 " + found.rows.front().value(0).toString() + " 引用了此视图，请先处理引用。");
}

QString alterViewVerb(const QString& definition) {
    auto bytes = definition.toUtf8();
    const std::string_view source(bytes.constData(), bytes.size());
    std::string error;
    if (!sql::isSingleStatement(source, sql::Dialect::SQLServer, error))
        fail(QString::fromStdString(error));
    const auto scanned = sql::lex(source, sql::Dialect::SQLServer);
    QVector<sql::Token> tokens;
    for (const auto& token : scanned.tokens) {
        if (token.kind != sql::TokenKind::Comment) tokens << token;
        if (tokens.size() == 4) break;
    }
    const auto word = [&](int i) {
        return i >= tokens.size() ? QByteArray{} : bytes.mid(tokens[i].begin, tokens[i].end - tokens[i].begin).toUpper();
    };
    int verb = 0;
    if (word(0) == "CREATE" && word(1) == "OR" && word(2) == "ALTER") verb = 2;
    if ((word(0) != "CREATE" && word(0) != "ALTER") || word(verb + 1) != "VIEW")
        fail("无法确认视图定义的类型。");
    bytes.replace(tokens[0].begin, tokens[verb].end - tokens[0].begin, "ALTER");
    return QString::fromUtf8(bytes);
}

QVector<QVector<QVariant>> viewColumns(Database& db, int id, const Cancellation& cancel) {
    return read(db, "SELECT column_id,name,user_type_id,max_length,precision,scale,collation_name,is_nullable "
                    "FROM sys.columns WHERE object_id=? ORDER BY column_id", cancel, {id}).rows;
}
}

void validateSqlServerViewRename(const ConnectionProfile& profile, const CatalogNode& node, const QString& newName) {
    if (profile.driver != driver || profile.readOnly || profile.http.enabled || node.kind != "view" ||
        node.schema.isEmpty() || node.object.isEmpty() || node.key.isEmpty() ||
        node.schema.compare("sys", Qt::CaseInsensitive) == 0 || node.schema.compare("information_schema", Qt::CaseInsensitive) == 0)
        fail("请选择可写连接中的用户视图。");
    if (newName.trimmed().isEmpty() || newName.size() > 128 || newName == node.object ||
        std::any_of(newName.cbegin(), newName.cend(), [](QChar ch) { return ch.unicode() < 32 || ch.unicode() == 127; }))
        fail("请输入不同的有效名称，长度上限为 128。");
}

CatalogObjectChangeResult renameSqlServerView(const ConnectionProfile& profile, const CatalogNode& node,
                                              const QString& newName, const Cancellation& cancel) {
    CatalogObjectChangeResult result;
    std::unique_ptr<Database> db;
    bool transaction = false, commitAttempted = false;
    try {
        validateSqlServerViewRename(profile, node, newName);
        auto connection = profile;
        if (!node.database.isEmpty()) connection.database = node.database;
        connection.advanced.initialSql.clear();
        db = connectDatabase(connection);
        const auto access = read(*db, "SELECT DB_NAME(),HAS_PERMS_BY_NAME(DB_NAME(),'DATABASE','VIEW DEFINITION')", cancel, {}, 1);
        if ((!connection.database.isEmpty() && access.rows.value(0).value(0).toString() != connection.database) ||
            !access.rows.value(0).value(1).toBool())
            fail("检查视图依赖需要当前数据库的 VIEW DEFINITION 权限。");
        read(*db,"SET LOCK_TIMEOUT 5000",cancel);
        read(*db, "BEGIN TRANSACTION", cancel);
        transaction = true;
        const auto original = readView(*db, node, cancel);
        verifyDependents(*db, node, original.id, cancel);
        const auto columns = viewColumns(*db, original.id, cancel);
        if (columns.isEmpty()) fail("无法读取视图的现有字段。");
        auto target = node;
        target.object = target.name = newName;
        const auto replay=original.indexed ? readSqlServerViewIndexReplay(*db,target,original.id,cancel) : QStringList{};
        const auto rewritten = alterViewVerb(rewriteSourceTarget(original.definition, connection, target));
        const auto oldName = viewQualifiedName(connection, node);
        read(*db, "EXEC sys.sp_rename @objname=?,@newname=?,@objtype=N'OBJECT'", cancel, {oldName, newName});
        // sp_rename holds the schema lock until commit. Recheck before ALTER VIEW
        // because ALTER VIEW drops every index present at execution time.
        const auto renamed = readView(*db, target, cancel);
        if (renamed.indexed!=original.indexed || renamed.createdAt != original.createdAt || renamed.definition != original.definition ||
            viewColumns(*db, renamed.id, cancel) != columns)
            fail("视图定义或字段在执行期间发生变化。");
        verifyDependents(*db, node, original.id, cancel);
        read(*db, QString("SET ANSI_NULLS ") + (original.ansiNulls ? "ON" : "OFF"), cancel);
        read(*db, QString("SET QUOTED_IDENTIFIER ") + (original.quotedIdentifier ? "ON" : "OFF"), cancel);
        if (original.indexed) {
            if (readSqlServerViewIndexReplay(*db,target,renamed.id,cancel)!=replay)
                fail("索引属性在重命名期间发生变化。");
            read(*db,"SET ANSI_PADDING,ANSI_WARNINGS,ARITHABORT,CONCAT_NULL_YIELDS_NULL ON",cancel);
            read(*db,"SET NUMERIC_ROUNDABORT OFF",cancel);
        }
        read(*db, rewritten, cancel);
        for (const auto& ddl : replay) read(*db,ddl,cancel);
        const auto after = readView(*db, target, cancel);
        if (after.indexed!=original.indexed ||
            (after.indexed && readSqlServerViewIndexReplay(*db,target,after.id,cancel)!=replay))
            fail("无法确认索引在重命名后完整保留，已回滚。");
        // SQL Server commonly stores the ALTER definition with a CREATE header.
        if (alterViewVerb(after.definition).trimmed() != rewritten.trimmed())
            fail("服务器保存的视图定义与生成的定义不一致，已回滚。");
        if (after.createdAt != original.createdAt)
            fail("无法确认视图在重命名前后的身份一致，已回滚。");
        if (after.ansiNulls != original.ansiNulls || after.quotedIdentifier != original.quotedIdentifier)
            fail("服务器未保留视图的 ANSI_NULLS 或 QUOTED_IDENTIFIER 设置，已回滚。");
        if (viewColumns(*db, after.id, cancel) != columns)
            fail("重编译将改变视图字段定义，已回滚。");
        commitAttempted = true;
        read(*db, "COMMIT TRANSACTION", cancel);
        transaction = false;
        result.applied = true;
    } catch (const std::exception& error) {
        result.cancelled = cancel->load();
        result.error = QString::fromUtf8(error.what());
        if (transaction && db) {
            try {
                read(*db, "IF @@TRANCOUNT>0 ROLLBACK TRANSACTION", cancellation());
            } catch (const std::exception&) {
                db.reset();
                result.error += "\n请刷新目录核对视图状态。";
            }
        }
        if (commitAttempted) result.error += "\n请刷新目录核对服务器提交状态。";
    }
    return result;
}
}
