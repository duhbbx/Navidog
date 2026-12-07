#include "quesail/debugger.hpp"
#include "postgres_catalog_names.hpp"
#include "mysql_routine_debugger.hpp"
#include "dameng_debugger.hpp"
#include "yashan_debugger.hpp"
#include "intersystems_debugger.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/sql.hpp"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>

namespace quesail {
namespace {
using K = DatabaseKind;
[[noreturn]] void fail(const QString &s) {
    throw std::runtime_error(s.toStdString());
}
QString lit(QString s, K k = K::PostgreSQL) {
    if (isMySqlFamily(k))
        return "CONVERT(X'" + QString::fromLatin1(s.toUtf8().toHex()) +
               "' USING utf8mb4)";
    s.replace("'", "''");
    if (usesPostgresCompatibleSql(k)) {
        s.replace("\\", "\\\\");
        return "E'" + s + "'";
    }
    return (k == K::SQLServer ? "N'" : "'") + s + "'";
}
QueryResult checked(Database &db, const QString &sql,
                    const Cancellation &cancel, QueryLimits limits = {}) {
    if (cancel->load())
        fail("调试操作已停止");
    auto r = db.executeDefinition(sql, limits, cancel);
    if (r.cancelled)
        fail("调试操作已停止");
    if (!r.error.isEmpty())
        fail(r.error);
    if (r.truncated || r.cellTruncated)
        fail("调试数据超过安全读取上限，未使用不完整快照");
    // Oracle exposes results of anonymous blocks as implicit result sets.
    if (r.rows.isEmpty())
        for (const auto &next : r.moreResults)
            if (!next.columns.isEmpty()) {
                if (!next.error.isEmpty())
                    fail(next.error);
                if (next.truncated || next.cellTruncated)
                    fail("调试数据超过安全读取上限");
                return next;
            }
    return r;
}
QString scalar(Database &db, const QString &sql, const Cancellation &cancel,
               QueryLimits limits = {}) {
    auto r = checked(db, sql, cancel, limits);
    return r.rows.isEmpty() || r.rows[0].isEmpty() ? QString{}
                                                   : r.rows[0][0].toString();
}
bool truth(const QVariant &v) {
    if (v.userType() == QMetaType::Bool)
        return v.toBool();
    const auto value = v.toString().trimmed().toLower();
    return value == "true" || value == "t" || value == "1";
}
QString oid(const QString &s) {
    if (!QRegularExpression("^[1-9][0-9]{0,9}$").match(s).hasMatch())
        fail("调试需要从目录选择带精确 OID 的例程");
    bool ok = false;
    auto n = s.toULongLong(&ok);
    if (!ok || n > 4294967295ULL)
        fail("例程 OID 无效");
    return s;
}
QString oracleCursor(const QString &declarations, const QString &body,
                     const QString &query) {
    return "DECLARE " + declarations + " c SYS_REFCURSOR; BEGIN " + body +
           " OPEN c FOR " + query + "; DBMS_SQL.RETURN_RESULT(c); END;";
}
QString variableName(const QString &v, K kind) {
    if (!QRegularExpression("^@?[\\p{L}_][\\p{L}\\p{N}_$#]*(?:\\.[\\p{L}_][\\p{"
                            "L}\\p{N}_$#]*)*$")
             .match(v)
             .hasMatch())
        fail("变量名称无效：" + v);
    if (kind == K::SQLServer && !v.startsWith('@'))
        fail("T-SQL 变量必须以 @ 开头");
    return v;
}
void jsonChildren(DebugVariable &parent, const QJsonValue &json, int &budget,
                  int depth = 0) {
    if (depth >= 8 || budget <= 0)
        return;
    auto append = [&](QString name, const QJsonValue &value) {
        if (--budget < 0)
            return;
        DebugVariable child;
        child.name = name;
        child.isNull = value.isNull();
        child.type = value.isArray()    ? "array"
                     : value.isObject() ? "record"
                     : value.isBool()   ? "boolean"
                     : value.isDouble() ? "number"
                                        : "text";
        child.value =
            value.isNull()     ? "NULL"
            : value.isString() ? value.toString()
            : value.isBool()   ? (value.toBool() ? "true" : "false")
            : value.isDouble() ? QString::number(value.toDouble(), 'g', 16)
            : value.isArray()
                ? QString::fromUtf8(QJsonDocument(value.toArray())
                                        .toJson(QJsonDocument::Compact))
                : QString::fromUtf8(QJsonDocument(value.toObject())
                                        .toJson(QJsonDocument::Compact));
        jsonChildren(child, value, budget, depth + 1);
        parent.children << child;
    };
    if (json.isArray()) {
        const auto array = json.toArray();
        for (int i = 0; i < array.size() && budget > 0; ++i)
            append("[" + QString::number(i + 1) + "]", array[i]);
    } else if (json.isObject()) {
        const auto object = json.toObject();
        for (auto it = object.begin(); it != object.end() && budget > 0; ++it)
            append(it.key(), it.value());
    }
}
QString logName(K k, const QString &schema = {}) {
    return (schema.isEmpty() ? QString{} : quoteIdentifier(schema, k) + ".") +
           quoteIdentifier("quesail_debug_log", k);
}
QString castText(K k, const QString &name) {
    if (k == K::SQLServer)
        return "CONVERT(nvarchar(max), " + name + ")";
    if (usesOracleSql(k) || k == K::SunDb || k == K::XuguDb || k == K::Redshift)
        return "TO_CHAR(" + name + ")";
    if (isMySqlFamily(k))
        return "CAST(" + name + " AS CHAR)";
    return "CAST(" + name + " AS text)";
}
} // namespace
QString debugLevelName(DebugLevel l) {
    switch (l) {
    case DebugLevel::Interactive:
        return "L1 完整交互调试";
    case DebugLevel::Limited:
        return "L2 有条件 / 有限调试";
    case DebugLevel::Assisted:
        return "L3 输出 / 日志辅助调试";
    }
    return {};
}
QString debugStateName(DebugState s) {
    switch (s) {
    case DebugState::Idle:
        return "未启动";
    case DebugState::Checking:
        return "检查环境";
    case DebugState::Ready:
        return "就绪";
    case DebugState::Starting:
        return "启动中";
    case DebugState::Waiting:
        return "等待其他会话";
    case DebugState::Running:
        return "运行中";
    case DebugState::Paused:
        return "已暂停";
    case DebugState::Finished:
        return "执行完成";
    case DebugState::Stopped:
        return "已停止，不可继续";
    case DebugState::Error:
        return "调试异常";
    }
    return {};
}
DebugCapabilities debugCapabilities(K k, const QString &version) {
    DebugCapabilities c;
    if (k==K::Oscar) {
        c.level=DebugLevel::Limited;
        c.backend=DebugBackend::Postgres;
        c.summary="使用神通自带的 PL/SQL 调试接口。启动独立目标会话需要管理员权限。";
    } else if ((usesPostgresCatalogDdl(k) && !usesGaussCatalog(k)) || k==K::YugabyteDb || usesRenamedPostgresCatalog(k)) {
        c.level = DebugLevel::Limited;
        c.backend = DebugBackend::Postgres;
        c.context = true;
        c.summary = k==K::UxDb
            ? "根据例程语言使用 UXDB 随附的 pldbgapi 或 plsqlpldbgapi。"
            : k==K::Kingbase
            ? "根据例程语言使用 pldbgapi 或 plsql_pldbgapi，需安装对应扩展。"
            : k==K::OpenTenBase
            ? "调试 PL/pgSQL 需要在同一协调节点部署与 OpenTenBase 匹配的 pldbgapi 和 plugin_debugger。"
            : k==K::Cloudberry
            ? "调试在协调节点执行的 PL/pgSQL，需要部署与 Cloudberry 匹配的 pldbgapi 和 plugin_debugger。"
            : "需安装 pldbgapi 并加载 plugin_debugger；环境检查通过后启用 L1。";
    } else if (usesOracleSql(k)) {
        c.level = DebugLevel::Limited;
        c.backend = DebugBackend::Oracle;
        c.context = true;
        c.summary = k == K::OceanBaseOracle
            ? "使用 DBMS_DEBUG。交互调试需要支持 DBMS_SQL.RETURN_RESULT 的 OceanBase 版本和目标对象调试权限。"
            : "需 DEBUG CONNECT SESSION、目标对象 DEBUG 权限及 COMPILE "
              "DEBUG；使用 DBMS_DEBUG。Oracle 12c 以上支持结果传回。";
    } else if (usesGaussCatalog(k)) {
        c.level = DebugLevel::Limited;
        c.backend = DebugBackend::OpenGauss;
        c.context = true;
        c.summary = k==K::GBase8c
            ? "需服务端提供 DBE_PLDEBUGGER 及调试权限，受部署模式限制。"
            : "需 DBE_PLDEBUGGER 和 gs_role_pldebugger；受服务器版本和部署模式限制。";
    } else if (k == K::YashanDb) {
        c.level = DebugLevel::Limited;
        c.backend = DebugBackend::YashanDb;
        c.summary = "使用官方 JDBC 调试接口。需要目标例程源码可见及拥有调试权限。";
    } else if (k == K::Dameng) {
        c.level = DebugLevel::Limited;
        c.backend = DebugBackend::Dameng;
        c.summary = "使用官方 dmdbg 登录独立调试会话。服务端需已初始化调试系统包。";
    } else if (isInterSystems(k) && interSystemsDebuggerAvailable()) {
        c.level=DebugLevel::Limited;
        c.backend=DebugBackend::InterSystems;
        c.summary="通过 Atelier Web Gateway 调试 ObjectScript 类方法。需配置源码 API 端口和 WebSocket。";
    } else if (k == K::SQLServer) {
        if (version.contains("Azure", Qt::CaseInsensitive)) {
            c.summary = "Azure SQL 不提供交互式 T-SQL "
                        "调试，使用输出、日志表和选区执行。";
        } else {
            c.level = DebugLevel::Limited;
            c.backend = DebugBackend::SqlServerExternal;
            c.summary = "SQL Server T-SQL 交互调试需要 Windows / DCOM "
                        "调试组件。Quesail 当前驱动不提供该协议，可生成调用 "
                        "SQL 在 Visual Studio 中调试，或使用输出 / 日志辅助。";
        }
    } else if (supportsSplFileTrace(k)) {
        c.summary = "使用 SPL 原生 TRACE 输出变量、调用和错误。文件由数据库服务器写入，可下载后在此查看。";
    } else if (k == K::SunDb) {
        c.summary = "使用 DBMS_OUTPUT 记录例程输出。在跟踪调用中查看同一数据库会话的输出。";
    } else if (k == K::XuguDb) {
        c.summary = "使用 DBMS_OUTPUT.PUT_LINE 记录变量，通过 JDBC 查看同一次调用的输出和诊断消息。";
    } else if (k == K::Redshift) {
        c.summary = "跟踪函数调用的查询状态、耗时和错误；存储过程还可通过 RAISE NOTICE 查看变量。";
    } else if (k == K::Trino) {
        c.summary = "使用当前编辑内容内联试跑 SQL 函数，查看返回值、错误及耗时。";
    } else
        c.summary = databaseKindName(k) +
                    " 没有 Quesail "
                    "可用的服务端交互调试接口。使用输出、日志追踪"
                    "或选区执行；这些操作不会模拟服务端断点。";
    return c;
}
DebugCapabilities inspectDebugEnvironment(Database &db,
                                          const ConnectionProfile &p,
                                          const CatalogNode &n,
                                          const Cancellation &cancel) {
    auto c = debugCapabilities(p.driver, p.serverVersion);
    auto add = [&](QString name, bool passed, QString guidance = {},
                   QString link = {}, bool required = true) {
        c.checks.push_back({name, guidance, link, passed, required});
    };
    add("例程类型", isRoutineObject(n.kind), "请选择存储过程或函数。");
    add("独立调试连接", !p.http.enabled,
        "HTTP 隧道不能保持交互调试会话，请使用直连或 SSH。");
    add("允许执行例程", !p.readOnly,
        "只读连接禁止启动可能修改数据的例程调试。");
    if (c.backend == DebugBackend::None) {
        add("交互式调试接口", false, c.summary);
        return c;
    }
    try {
        if (c.backend == DebugBackend::SqlServerExternal) {
            const auto edition = scalar(
                db,
                "SELECT CONVERT(nvarchar(128),SERVERPROPERTY('EngineEdition'))",
                cancel);
            if (edition == "5" || edition == "6" || edition == "8" ||
                edition == "11" || edition == "12") {
                c.level = DebugLevel::Assisted;
                c.backend = DebugBackend::None;
                c.summary =
                    "当前 Azure SQL / 托管 SQL 服务不支持 T-SQL 交互调试。";
            }
            add("原生调试协议", false, c.summary,
                "https://learn.microsoft.com/en-us/sql/ssdt/debugger/"
                "transact-sql-debugger");
            return c;
        }
        if (p.driver==K::Oscar) {
            const auto target=readSourceDefinition(db,p,n,cancel);
            const auto targetOid=oid(target.creationContext.value("oscarOid").toString());
            const auto owned=checked(db,
                "SELECT LOWER(l.lanname),u.usesuper FROM SYS_PROC p JOIN SYS_LANGUAGE l ON l.oid=p.prolang "
                "CROSS JOIN INFO_SCHEM.V_SYS_USER u WHERE u.usename=CURRENT_USER AND p.oid="+targetOid,cancel);
            add("神通 PL/SQL 例程和管理员权限",owned.rows.size()==1 &&
                owned.rows.front().value(0).toString()=="ploscar" && truth(owned.rows.front().value(1)),
                "请选择具有原生 OID 的 PL/SQL 例程，并使用神通管理员账号。");
            const auto api=checked(db,"SELECT n.nspname,LOWER(p.proname) FROM SYS_PROC p "
                "JOIN SYS_NAMESPACE n ON n.oid=p.pronamespace JOIN SYS_LANGUAGE l ON l.oid=p.prolang "
                "WHERE LOWER(p.proname) LIKE 'pldbg!_%' ESCAPE '!' AND LOWER(l.lanname)='internal'",cancel);
            QMap<QString,QSet<QString>> groups;
            for (const auto& row:api.rows)
                groups[row.value(0).toString()].insert(row.value(1).toString());
            const QSet<QString> required{"pldbg_create_listener","pldbg_set_global_breakpoint",
                "pldbg_wait_for_target","pldbg_wait_for_breakpoint","pldbg_abort_target",
                "pldbg_continue","pldbg_step_into","pldbg_step_over","pldbg_get_stack",
                "pldbg_select_frame","pldbg_get_variables","pldbg_get_source","pldbg_set_breakpoint","pldbg_drop_breakpoint"};
            for (auto it=groups.cbegin();it!=groups.cend();++it)
                if ((required-it.value()).isEmpty()) {
                    if (!c.apiSchema.isEmpty()) fail("内置调试目录不唯一。");
                    c.apiSchema=it.key();
                }
            add("神通内置调试目录",!c.apiSchema.isEmpty(),"服务器需要提供完整的原生 PL/SQL 调试接口。");
            add("独立会话标识",scalar(db,"SELECT CURRENT_SESSION_ID()",cancel).toInt()>0,
                "断点只关联本次启动的目标会话。");
        } else if (c.backend == DebugBackend::Postgres) {
            const PostgresCatalogNames names(p.driver);
            const auto priv = checked(db,
                "SELECT l.lanname,has_function_privilege(p.oid,'EXECUTE'),r.rolsuper "
                "FROM " + names.object("proc") + " p JOIN " + names.object("language") +
                " l ON l.oid=p.prolang CROSS JOIN " + names.object("roles") +
                " r WHERE r.rolname=current_user AND p.oid=" + oid(n.key), cancel);
            const auto language = priv.rows.isEmpty() ? QString{} : priv.rows.front().value(0).toString().toLower();
            const bool uxdb=p.driver==K::UxDb;
            const bool plsql = usesRenamedPostgresCatalog(p.driver) && language=="plsql";
            const bool supported = language=="plpgsql" || (uxdb && language=="pluxsql") || plsql;
            add("可调试例程语言", supported,
                uxdb ? "请选择 PL/uxSQL 或 PL/SQL 例程。" :
                p.driver==K::Kingbase ? "请选择 PL/pgSQL 或 PL/SQL 例程。" :
                "请选择 PL/pgSQL 例程，并从目录重新读取精确签名。");
            if (!supported) return c;
            add("例程执行 / 调试权限",
                truth(priv.rows.front().value(1)) && truth(priv.rows.front().value(2)),
                "需要目标例程 EXECUTE 权限和全局监听所需的管理员权限。");
            const QString extension = plsql ? (uxdb ? "plsqlpldbgapi" : "plsql_pldbgapi") : "pldbgapi";
            const auto ext = checked(db,
                "SELECT n.nspname FROM " + names.object("extension") + " e JOIN " +
                names.object("namespace") + " n ON n.oid=e.extnamespace WHERE LOWER(e.extname)=" +
                lit(extension), cancel);
            const bool installed = !ext.rows.isEmpty();
            const QString docs = p.driver==K::HighGo ? "https://www.highgo.com/document/zh-cn/way/windows_client_tools.html" :
                uxdb ? "https://www.uxdb.net.cn/download" : plsql
                ? "https://help.kingbase.com.cn/v8.6.7.12/development/sql-plsql/ref-extended-plug-in/plsql_pldbgapi.html"
                : "https://github.com/EnterpriseDB/pldebugger";
            add(extension + " 扩展", installed,
                "请由 DBA 在目标数据库安装 " + extension + "。", docs);
            if (!installed) return c;
            c.apiSchema = plsql && !uxdb ? QString("plsql_debug") : ext.rows.front().value(0).toString();
            c.apiFunctionPrefix = plsql ? (uxdb ? "plsql" : "plsql_") : "";
            if (!plsql || uxdb) {
                const QString module=plsql ? "plsqlplugin_debugger" : "plugin_debugger";
                const auto preload = scalar(db, "SHOW shared_preload_libraries", cancel);
                auto modules=preload.split(',');
                for (auto& name:modules) name=name.trimmed().section('/',-1).remove('"');
                add(module + " 预加载", modules.contains(module),
                    "请由 DBA 将 " + module + " 加入 shared_preload_libraries 并重启服务。", docs);
            }
            const auto api = quoteIdentifier(c.apiSchema, p.driver) + "." + c.apiFunctionPrefix;
            try {
                checked(db, "SELECT * FROM " + api + "pldbg_get_proxy_info()", cancel);
                add("调试 API 可加载", true);
            } catch (const std::exception &e) {
                add("调试 API 可加载", false, QString::fromUtf8(e.what()), docs);
            }
            const auto connectionSlots = checked(db,
                "SELECT count(*),current_setting('max_connections')::integer-"
                "current_setting('superuser_reserved_connections')::integer FROM " +
                names.object("stat_activity"), cancel);
            add("至少两个可用连接",
                !connectionSlots.rows.isEmpty() &&
                    connectionSlots.rows[0][1].toInt() -
                            connectionSlots.rows[0][0].toInt() >=
                        2,
                "直接调试需要独立控制 / 目标连接；请释放连接或提高连接上限。");
            add("复合变量 / 表达式边界", true,
                "上游 pldbgapi 不暴露 record 字段；数组和 JSON "
                "可展开。表达式使用暂停变量快照在控制连接计算，不共享目标事务或"
                "临时对象。",
                {}, false);
            if (p.driver == K::PolarDbPostgres) {
                add("PolarDB 调试连接配额", true,
                    "PolarDB 版本可能限制调试连接数量（部分版本为 3）。通用 "
                    "API "
                    "无法原子预留配额；若启动被拒绝，将显示服务器原始错误，请关"
                    "闭其他调试会话后重试。",
                    {}, false);
            }
        } else if (c.backend == DebugBackend::Oracle) {
            auto r =
                checked(db,
                        "SELECT privilege FROM session_privs WHERE privilege "
                        "IN ('DEBUG CONNECT SESSION','DEBUG ANY "
                        "PROCEDURE','EXECUTE ANY PROCEDURE')",
                        cancel);
            bool connect = false, any = false, executeAny = false;
            for (const auto &row : r.rows) {
                connect |= row[0].toString() == "DEBUG CONNECT SESSION";
                any |= row[0].toString() == "DEBUG ANY PROCEDURE";
                executeAny |= row[0].toString() == "EXECUTE ANY PROCEDURE";
            }
            add("DEBUG CONNECT SESSION", connect,
                "请 DBA 授予 DEBUG CONNECT SESSION。",
                "https://docs.oracle.com/en/database/oracle/oracle-database/26/"
                "arpls/DBMS_DEBUG.html");
            if (p.driver == K::OceanBaseOracle) {
                auto status = scalar(db, "SELECT status FROM sys.all_objects WHERE owner=" +
                    lit(n.schema, p.driver) + " AND object_name=" + lit(n.object, p.driver) +
                    " AND object_type=" + lit(n.kind.toUpper(), p.driver) + " AND subobject_name IS NULL", cancel);
                add("例程有效", status == "VALID", "请确认目标例程有效，并使用 COMPILE DEBUG 生成调试信息。");
            } else {
                auto obj =
                    checked(db,
                            "SELECT plsql_debug FROM all_plsql_object_settings "
                            "WHERE owner=" +
                                lit(n.schema, K::Oracle) +
                                " AND name=" + lit(n.object, K::Oracle) +
                                " AND type=" + lit(n.kind.toUpper(), K::Oracle),
                            cancel);
                add("例程调试信息",
                    !obj.rows.isEmpty() && obj.rows[0][0].toString() == "TRUE",
                    "由对象所有者执行 ALTER " + n.kind.toUpper() + " " +
                        quoteIdentifier(n.schema, K::Oracle) + "." +
                        quoteIdentifier(n.object, K::Oracle) +
                        " COMPILE DEBUG；此处不会自动重新编译。");
            }
            auto owner = scalar(db, "SELECT USER FROM dual", cancel);
            auto grants = checked(
                db,
                "SELECT privilege FROM all_tab_privs WHERE table_schema=" +
                    lit(n.schema, K::Oracle) +
                    " AND table_name=" + lit(n.object, K::Oracle) +
                    " AND grantee IN (USER,'PUBLIC') AND privilege IN "
                    "('DEBUG','EXECUTE')",
                cancel);
            bool debug = any || owner == n.schema,
                 execute = owner == n.schema || executeAny;
            for (const auto &row : grants.rows) {
                debug |= row[0].toString() == "DEBUG";
                execute |= row[0].toString() == "EXECUTE";
            }
            add("对象 DEBUG / EXECUTE 权限", debug && execute,
                "请 DBA "
                "核对对象授权；通过角色获得的授权可能需要直接授予当前用户。");
            if (p.driver == K::OceanBaseOracle) {
                const auto canReadResults = checked(db,
                    oracleCursor({}, {}, "SELECT 1 FROM dual"), cancel);
                add("OceanBase 隐式结果", canReadResults.rows.size() == 1 && canReadResults.rows[0].value(0).toInt() == 1,
                    "需要支持 DBMS_SQL.RETURN_RESULT 的版本。4.4.2 系列从 4.4.2.3 hotfix1 起提供。");
            }
            const auto debuggerApi = checked(db,
                oracleCursor("a BINARY_INTEGER; b BINARY_INTEGER;",
                             "DBMS_DEBUG.PROBE_VERSION(a,b);", "SELECT a,b FROM dual"), cancel);
            add("DBMS_DEBUG API", p.driver != K::OceanBaseOracle || debuggerApi.rows.size() == 1,
                "请确认当前 OceanBase 租户可访问 DBMS_DEBUG。");
            if (p.driver == K::Oracle) {
                auto version = scalar(db,
                    "SELECT version FROM product_component_version WHERE product LIKE 'Oracle%Database%'", cancel);
                add("Oracle 12c 及以上", version.section('.', 0, 0).toInt() >= 12,
                    "当前驱动使用 DBMS_SQL.RETURN_RESULT 传回调试数据，需要 Oracle 12c 及以上。");
            }
        } else {
            auto funcs = checked(
                db,
                "SELECT p.proname FROM pg_proc p JOIN pg_namespace n ON "
                "n.oid=p.pronamespace WHERE lower(n.nspname)='dbe_pldebugger'",
                cancel);
            QSet<QString> names;
            for (const auto &row : funcs.rows)
                names.insert(row[0].toString().toLower());
            bool api = true;
            for (const auto &name :
                 QStringList{"turn_on", "attach", "next", "step", "continue",
                             "abort", "info_locals", "backtrace", "info_code",
                             "add_breakpoint", "delete_breakpoint", "finish"})
                api &= names.contains(name);
            add("DBE_PLDEBUGGER API", api,
                "需要支持 DBE_PLDEBUGGER 的单机版本，并启用调试组件。",
                p.driver==K::MogDb ? "https://docs.mogdb.io/en/mogdb/v5.0/DBE_PLDEBUGGER.attach/" :
                "https://docs.opengauss.org/en/docs/latest/sql_reference/dbe_pldebugger_schema.html");
            auto allowed =
                scalar(db,
                       "SELECT rolsuper OR EXISTS(SELECT 1 FROM pg_catalog.pg_roles d "
                       "WHERE d.rolname='gs_role_pldebugger' AND pg_has_role(current_user,d.oid,'MEMBER'))"
                       " FROM pg_catalog.pg_roles WHERE rolname=current_user",
                       cancel);
            add("调试角色",
                allowed == "t" || allowed == "true" || allowed == "1",
                "请 DBA 授予 gs_role_pldebugger 角色。");
            oid(n.key);
            add("例程 OID", true);
        }
    } catch (const std::exception &e) {
        add("服务端检查", false, QString::fromUtf8(e.what()));
    }
    c.ready = std::all_of(c.checks.begin(), c.checks.end(), [](const auto &x) {
        return !x.required || x.passed;
    });
    if (c.ready && c.backend != DebugBackend::OpenGauss)
        c.level = DebugLevel::Interactive;
    return c;
}
QJsonObject debugBreakpointJson(const DebugBreakpoint &b) {
    return {{"routine", b.routine},
            {"schema", b.schema},
            {"key", b.key},
            {"line", b.line},
            {"condition", b.condition},
            {"hitCount", b.hitCount},
            {"enabled", b.enabled}};
}
DebugBreakpoint debugBreakpointFromJson(const QJsonObject &j) {
    DebugBreakpoint b;
    b.routine = j["routine"].toString().left(256);
    b.schema = j["schema"].toString().left(256);
    b.key = j["key"].toString().left(256);
    b.line = qBound(1, j["line"].toInt(1), 1000000);
    b.condition = j["condition"].toString().left(4096);
    b.hitCount = qBound(0, j["hitCount"].toInt(), 1000000000);
    b.enabled = j["enabled"].toBool(true);
    return b;
}
QVector<DebugVariable>
discoverDebugVariables(const QString &text, K kind, int cursorLine,
                       const QVector<CatalogNode> &parameters) {
    QVector<DebugVariable> result;
    QSet<QString> seen;
    auto add = [&](QString name, QString type, bool param) {
        if (result.size() >= 256 || seen.contains(name.toCaseFolded()))
            return;
        seen.insert(name.toCaseFolded());
        DebugVariable v;
        v.name = name;
        v.type = type;
        v.parameter = param;
        result << v;
    };
    for (const auto &p : parameters)
        if (p.name != "RETURN") {
            auto type = p.detail;
            type.remove(
                QRegularExpression("^(?:IN/OUT|INOUT|IN|OUT|VARIADIC)\\s+",
                                   QRegularExpression::CaseInsensitiveOption));
            add(p.name, type, true);
        }
    // Strip comments and string literal contents while retaining newlines.
    QString clean = text.left(256 * 1024);
    bool block = false, line = false;
    QChar quote;
    for (int i = 0; i < clean.size(); ++i) {
        auto c = clean[i];
        auto next = i + 1 < clean.size() ? clean[i + 1] : QChar{};
        if (line) {
            if (c == '\n')
                line = false;
            else
                clean[i] = ' ';
            continue;
        }
        if (block) {
            if (c == '*' && next == '/') {
                clean[i] = clean[i + 1] = ' ';
                ++i;
                block = false;
            } else if (c != '\n')
                clean[i] = ' ';
            continue;
        }
        if (!quote.isNull()) {
            if (c == quote) {
                if (next == quote) {
                    clean[i] = clean[i + 1] = ' ';
                    ++i;
                    continue;
                }
                quote = {};
            }
            if (c != '\n')
                clean[i] = ' ';
            continue;
        }
        if (c == '-' && next == '-') {
            clean[i] = clean[i + 1] = ' ';
            ++i;
            line = true;
            continue;
        }
        if (c == '/' && next == '*') {
            clean[i] = clean[i + 1] = ' ';
            ++i;
            block = true;
            continue;
        }
        if (c == '\'') {
            quote = c;
            clean[i] = ' ';
        }
    }
    const auto declarationPrefix = supportsSplFileTrace(kind)
        ? QStringLiteral("(?:^|[;\\n])\\s*DEFINE\\s+")
        : QStringLiteral("(?:^|[;\\n])\\s*(?:DECLARE\\s+)?");
    QRegularExpression decl(declarationPrefix +
        "(@?[\\p{L}_][\\p{L}\\p{N}_$#]*)\\s+(?:"
        "(?:IN\\s+OUT|INOUT|IN|OUT|CONSTANT)\\s+)?([\\p{L}_][\\p{L}\\p{N}_.$#]*"
        "(?:\\s*\\([^;\\n]*?\\))?(?:\\[\\])?)",
        QRegularExpression::CaseInsensitiveOption);
    const QSet<QString> skip = {
        "procedure", "function", "declare", "create",   "alter",  "begin",
        "end",       "return",   "returns", "raise",    "select", "insert",
        "update",    "delete",   "if",      "elsif",    "else",   "when",
        "while",     "for",      "loop",    "language", "as",     "is",
        "exception", "null",     "open",    "fetch",    "close",  "execute",
        "call",      "grant"};
    const auto lines = clean.split('\n');
    QString before;
    for (int i = 0; i < qMin(cursorLine, int(lines.size())); ++i)
        before += lines[i] + '\n';
    struct Scope {
        int id;
        bool pending = false, sqlCase = false;
    };
    QVector<Scope> scopes{{0, false, false}};
    int nextScope = 1;
    auto events = QRegularExpression("\\b(DECLARE|BEGIN|CASE|END)\\b",
                                     QRegularExpression::CaseInsensitiveOption)
                      .globalMatch(before);
    QVector<QRegularExpressionMatch> boundaries;
    while (events.hasNext())
        boundaries << events.next();
    int boundary = 0;
    auto scanTo = [&](int position) {
        while (boundary < boundaries.size() &&
               boundaries[boundary].capturedStart() < position) {
            const auto event = boundaries[boundary++];
            const auto word = event.captured().toUpper();
            if (word == "DECLARE" &&
                (usesOracleSql(kind) || usesPostgresCompatibleSql(kind)))
                scopes.push_back({nextScope++, true, false});
            else if (word == "BEGIN") {
                if (scopes.last().pending)
                    scopes.last().pending = false;
                else
                    scopes.push_back({nextScope++, false, false});
            } else if (word == "CASE")
                scopes.push_back({nextScope++, false, true});
            else if (word == "END") {
                const auto suffix =
                    QRegularExpression(
                        "^\\s*(IF|LOOP|CASE)\\b",
                        QRegularExpression::CaseInsensitiveOption)
                        .match(before.mid(event.capturedEnd()));
                if (suffix.hasMatch() && suffix.captured(1).compare(
                                             "CASE", Qt::CaseInsensitive) != 0)
                    continue;
                if (scopes.size() > 1)
                    scopes.removeLast();
                if (suffix.hasMatch()) {
                    while (boundary < boundaries.size() &&
                           boundaries[boundary].capturedStart() <
                               event.capturedEnd() + suffix.capturedEnd())
                        ++boundary;
                }
            }
        }
    };
    struct Declaration {
        QString name, type;
        int scope;
    };
    QVector<Declaration> discovered;
    auto matches = decl.globalMatch(before);
    while (matches.hasNext()) {
        auto m = matches.next();
        auto name = m.captured(1);
        if (skip.contains(name.toLower()))
            continue;
        if (kind == K::SQLServer && !name.startsWith('@'))
            continue;
        scanTo(m.capturedStart(1));
        int scope = 0;
        for (auto it = scopes.crbegin(); it != scopes.crend(); ++it)
            if (!it->sqlCase) {
                scope = it->id;
                break;
            }
        discovered.push_back({name, m.captured(2), scope});
    }
    scanTo(before.size() + 1);
    QSet<int> active;
    for (const auto &scope : scopes)
        active.insert(scope.id);
    const auto declaredParameters = result;
    result.clear();
    seen.clear();
    for (auto it = discovered.crbegin(); it != discovered.crend(); ++it)
        if (kind == K::SQLServer || active.contains(it->scope))
            add(it->name, it->type, false);
    for (const auto &parameter : declaredParameters)
        add(parameter.name, parameter.type, true);
    return result;
}
bool canTraceSplDefinition(const SourceDefinition &definition) {
    return definition.exists && isRoutineObject(definition.node.kind) &&
        definition.creationContext.value("language").toString() == "SPL";
}
QString splTraceStartSql(const QString &serverPath) {
    if (serverPath.trimmed().isEmpty() || serverPath.toUtf8().size() > 255 ||
        std::any_of(serverPath.cbegin(), serverPath.cend(), [](QChar c) {
            return c.category() == QChar::Other_Control;
        }))
        fail("请填写有效的服务器追踪文件路径（最多 255 字节）。");
    return "SET DEBUG FILE TO " + lit(serverPath, K::Informix) + ";\nTRACE ON;\n";
}
bool canInsertRoutineTrace(K kind, const SourceDefinition& definition) {
    return kind != K::Trino && (kind != K::Redshift || definition.node.kind == "procedure");
}

QString debugOutputSql(K kind, const QStringList &variables,
                       bool functionBody) {
    if (variables.size() > 256)
        fail("一次最多插入 256 个变量");
    QStringList lines;
    for (auto v : variables) {
        variableName(v, kind);
        if (supportsSplFileTrace(kind)) {
            if (v.startsWith('@'))
                fail("SPL 变量不能以 @ 开头");
            lines << "TRACE " + lit(v + "=", kind) + ";\nTRACE " + v + ";";
        } else if (kind == K::XuguDb)
            lines << "DBMS_OUTPUT.PUT_LINE(" + lit(v + "=", kind) +
                " || COALESCE(" + castText(kind, v) + ", 'NULL'));";
        else if (usesOracleSql(kind) || kind == K::SunDb)
            lines << "DBMS_OUTPUT.PUT_LINE(" + lit(v + "=", kind) + " || " +
                         castText(kind, v) + ");";
        else if (kind == K::Redshift) {
            if (functionBody) fail("Redshift SQL 函数支持查询诊断，存储过程可以插入变量输出。");
            lines << "RAISE NOTICE '% = %', " + lit(v, kind) + ", " + v + ";";
        } else if (usesPostgresCompatibleSql(kind))
            lines << "RAISE NOTICE '% = %', " + lit(v, kind) + ", " + v + ";";
        else if (kind == K::SQLServer)
            lines << "PRINT " + lit(v + "=", kind) + " + COALESCE(" +
                         castText(kind, v) + ", N'NULL');";
        else if (isMySqlFamily(kind)) {
            if (functionBody)
                fail(
                    "MySQL 函数不能返回调试 SELECT 结果集；请使用日志表追踪。");
            lines << "SELECT " + lit(v + "=", kind) + ", " + v + ";";
        } else
            lines << "SELECT " + v + " AS " + quoteIdentifier(v, kind) + ";";
    }
    return lines.join('\n') + '\n';
}
static QString debugLogTableDefinitionSql(K k) {
    if (usesOracleSql(k))
        return "CREATE TABLE quesail_debug_log (id NUMBER GENERATED ALWAYS AS "
               "IDENTITY PRIMARY KEY, run_id VARCHAR2(64) NOT NULL, "
               "recorded_at TIMESTAMP DEFAULT SYSTIMESTAMP, routine_name "
               "VARCHAR2(512), variable_name VARCHAR2(256), variable_value "
               "CLOB);";
    if (k == K::SQLServer)
        return "IF OBJECT_ID(N'quesail_debug_log', N'U') IS NULL\nCREATE TABLE "
               "quesail_debug_log (id BIGINT IDENTITY(1,1) PRIMARY KEY, run_id "
               "NVARCHAR(64) NOT NULL, recorded_at DATETIME2 DEFAULT "
               "SYSUTCDATETIME(), routine_name NVARCHAR(512), variable_name "
               "NVARCHAR(256), variable_value NVARCHAR(MAX));";
    if (isMySqlFamily(k))
        return "CREATE TABLE IF NOT EXISTS quesail_debug_log (id BIGINT "
               "AUTO_INCREMENT PRIMARY KEY, run_id VARCHAR(64) NOT NULL, "
               "recorded_at TIMESTAMP(6) DEFAULT CURRENT_TIMESTAMP(6), "
               "routine_name VARCHAR(512), variable_name VARCHAR(256), "
               "variable_value LONGTEXT, INDEX debug_run_order (run_id, id));";
    if (usesPostgresCompatibleSql(k))
        return "CREATE TABLE IF NOT EXISTS quesail_debug_log (id BIGINT "
               "GENERATED ALWAYS AS IDENTITY PRIMARY KEY, run_id VARCHAR(64) "
               "NOT NULL, recorded_at TIMESTAMPTZ DEFAULT clock_timestamp(), "
               "routine_name TEXT, variable_name TEXT, variable_value "
               "TEXT);\nCREATE INDEX IF NOT EXISTS quesail_debug_run_order ON "
               "quesail_debug_log(run_id,id);";
    return "CREATE TABLE IF NOT EXISTS quesail_debug_log (id INTEGER PRIMARY "
           "KEY AUTOINCREMENT, run_id TEXT NOT NULL, recorded_at TEXT DEFAULT "
           "CURRENT_TIMESTAMP, routine_name TEXT, variable_name TEXT, "
           "variable_value TEXT);";
}
QString debugLogTableSql(K k, const QString &schema) {
    if (k == K::SQLServer)
        return "IF OBJECT_ID(" + lit(logName(k, schema), k) +
               ", N'U') IS NULL\nCREATE TABLE " + logName(k, schema) +
               " (id BIGINT IDENTITY(1,1) PRIMARY KEY, run_id NVARCHAR(64) NOT "
               "NULL, recorded_at DATETIME2 DEFAULT SYSUTCDATETIME(), "
               "routine_name NVARCHAR(512), variable_name NVARCHAR(256), "
               "variable_value NVARCHAR(MAX));";
    return debugLogTableDefinitionSql(k).replace("quesail_debug_log",
                                                 logName(k, schema));
}
QString debugLogInsertSql(K k, const QString &run, const QString &routine,
                          const QStringList &variables, const QString &schema) {
    QStringList out;
    if (variables.size() > 256)
        fail("一次最多插入 256 个变量");
    for (auto v : variables) {
        variableName(v, k);
        out << "INSERT INTO " + logName(k, schema) +
                   " (run_id,routine_name,variable_name,variable_value) VALUES "
                   "(" +
                   lit(run, k) + "," + lit(routine, k) + "," + lit(v, k) + "," +
                   castText(k, v) + ");";
    }
    return out.join('\n') + '\n';
}
QString debugTraceSql(K k, const QString &run, const QString &variable,
                      const QString &schema) {
    return "SELECT id,recorded_at,routine_name,variable_name,variable_value "
           "FROM " +
           logName(k, schema) + " WHERE run_id=" + lit(run, k) +
           (variable.isEmpty() ? QString{}
                               : " AND variable_name=" + lit(variable, k)) +
           " ORDER BY id" +
           (usesOracleSql(k)    ? " FETCH FIRST 1000 ROWS ONLY"
            : k == K::SQLServer ? " OFFSET 0 ROWS FETCH NEXT 1000 ROWS ONLY"
                                : " LIMIT 1000") +
           ";";
}
QString debugContextText(const DebugStart &start, const DebugSnapshot &snap) {
    QString out =
        "Quesail 数据库调试上下文\n时间：" +
        QDateTime::currentDateTime().toString(Qt::ISODate) + "\n例程：" +
        start.definition.node.schema + "." + start.definition.node.object +
        "\n状态：" + debugStateName(snap.state) + "\n行号：" +
        QString::number(snap.line) + "\n调用 / 参数（可能包含敏感数据）：\n" +
        start.invocation.left(65536) + "\n变量快照：\n";
    for (const auto &v : snap.variables)
        out += v.name + " (" + v.type +
               ") = " + (v.stale ? "[执行后未更新] " : "") +
               (v.error.isEmpty() ? v.value : v.error).left(4096) + '\n';
    out += "监视：\n";
    for (const auto &v : snap.watches)
        out += v.name + " = " +
               (v.error.isEmpty() ? v.value : v.error).left(4096) + '\n';
    for (const auto &f : snap.frames)
        out += "帧 " + QString::number(f.index) + " " + f.routine + ":" +
               QString::number(f.line) + '\n';
    if (!snap.error.isEmpty())
        out += "错误：" + snap.error;
    return out.left(256 * 1024);
}

struct DebugSession::Impl {
    ConnectionProfile profile;
    Factory factory;
    std::unique_ptr<MySqlRoutineDebugger> mysql;
    std::unique_ptr<DamengDebugger> dameng;
    std::unique_ptr<YashanDebugger> yashan;
    std::unique_ptr<InterSystemsDebugger> interSystems;
    std::unique_ptr<Database> control;
    DebugCapabilities capabilities;
    DebugStart start;
    DebugSnapshot snapshot;
    QVector<DebugBreakpoint> breakpoints, installed;
    QStringList expressions;
    QMap<QString, int> serverBreakpoints;
    Cancellation targetCancel;
    std::thread target;
    struct TargetResult {
        std::mutex mutex;
        QueryResult result;
        std::atomic_bool done{false};
        std::atomic_bool release{false};
    };
    std::shared_ptr<TargetResult> targetResult;
    int listener = 0, session = 0, selected = 0;
    bool attached = false, global = false;
    QMap<QString, QString> sourceCache;
    QString api() const {
        return quoteIdentifier(capabilities.apiSchema, profile.driver) + "." + capabilities.apiFunctionPrefix;
    }
    QString pg(const QString &function, const QString &args) const {
        return "SELECT * FROM " + api() + function + "(" + args + ")";
    }
    QString num() const { return QString::number(session); }
    QString bpKey(const DebugBreakpoint &b) const {
        return b.schema + "." + b.routine + ":" + b.key + ":" +
               QString::number(b.line);
    }
    void checkStatus(const QString &status, const QString &operation) {
        if (status != "0")
            fail(operation + "失败，DBMS_DEBUG 状态码：" + status);
    }
    QueryResult oracleStatus(const QString &expression,
                             const Cancellation &cancel) {
        auto r = checked(*control,
                         oracleCursor("s BINARY_INTEGER;",
                                      "s := " + expression + ";",
                                      "SELECT s FROM dual"),
                         cancel);
        if (r.rows.isEmpty())
            fail("DBMS_DEBUG 未返回状态");
        checkStatus(r.rows[0][0].toString(), expression.section('(', 0, 0));
        return r;
    }
    void setBreakpoints(QVector<DebugBreakpoint> next,
                        const Cancellation &cancel) {
        if (next.size() > 512)
            fail("最多支持 512 个断点");
        for (auto &b : next) {
            if (profile.driver==K::Oscar && b.routine==start.definition.node.object &&
                b.schema==start.definition.node.schema && b.key==start.definition.node.key)
                b.key=oid(start.definition.creationContext.value("oscarOid").toString());
            if (b.line < 1 || b.line > 1000000 || b.condition.size() > 4096 ||
                b.hitCount < 0)
                fail("断点配置超出范围");
            for (const auto &old : breakpoints)
                if (bpKey(b) == bpKey(old))
                    b.hits = old.hits;
        }
        if (!attached) {
            breakpoints = std::move(next);
            return;
        }
        for (const auto &b : installed) {
            if (std::any_of(next.begin(), next.end(), [&](const auto &v) {
                    return v.enabled && bpKey(v) == bpKey(b);
                }))
                continue;
            if (capabilities.backend == DebugBackend::Postgres)
                checked(
                    *control,
                    pg("pldbg_drop_breakpoint", num() + "," + oid(b.key) + "," +
                                                    QString::number(b.line)),
                    cancel);
            else if (capabilities.backend == DebugBackend::Oracle)
                oracleStatus(
                    "DBMS_DEBUG.DELETE_BREAKPOINT(" +
                        QString::number(serverBreakpoints.value(bpKey(b))) +
                        ")",
                    cancel);
            else
                checked(*control,
                        "SELECT dbe_pldebugger.delete_breakpoint(" +
                            QString::number(serverBreakpoints.value(bpKey(b))) +
                            ")",
                        cancel);
        }
        QVector<DebugBreakpoint> active;
        for (const auto &b : next)
            if (b.enabled) {
                const auto exists = std::any_of(
                    installed.begin(), installed.end(),
                    [&](const auto &old) { return bpKey(old) == bpKey(b); });
                if (!exists) {
                    if (capabilities.backend == DebugBackend::Postgres) {
                        auto r = checked(*control,
                                         pg("pldbg_set_breakpoint",
                                            num() + "," + oid(b.key) + "," +
                                                QString::number(b.line)),
                                         cancel);
                        if (r.rows.isEmpty() || !truth(r.rows[0][0]))
                            fail("服务器拒绝断点：" + b.routine + ":" +
                                 QString::number(b.line));
                    } else if (capabilities.backend == DebugBackend::Oracle) {
                        auto r = checked(
                            *control,
                            oracleCursor(
                                "p DBMS_DEBUG.PROGRAM_INFO; b BINARY_INTEGER; "
                                "s BINARY_INTEGER;",
                                "p.namespace := "
                                "DBMS_DEBUG.namespace_pkgspec_or_toplevel; "
                                "p.owner := " +
                                    lit(b.schema, K::Oracle) +
                                    "; p.name := " + lit(b.routine, K::Oracle) +
                                    "; s := DBMS_DEBUG.SET_BREAKPOINT(p," +
                                    QString::number(b.line) + ",b);",
                                "SELECT s,b FROM dual"),
                            cancel);
                        if (r.rows.isEmpty())
                            fail("未返回 Oracle 断点");
                        checkStatus(r.rows[0][0].toString(), "设置断点");
                        serverBreakpoints[bpKey(b)] = r.rows[0][1].toInt();
                    } else {
                        auto id =
                            scalar(*control,
                                   "SELECT dbe_pldebugger.add_breakpoint(" +
                                       lit(oid(b.key)) + "," +
                                       QString::number(b.line) + ")",
                                   cancel)
                                .toInt();
                        if (id < 0)
                            fail("服务器拒绝断点；请选择 info_code 标为 "
                                 "canbreak 的可执行行。");
                        serverBreakpoints[bpKey(b)] = id;
                    }
                }
                active << b;
            }
        installed = std::move(active);
        breakpoints = std::move(next);
    }
    void location(const QueryResult &r) {
        if (r.rows.isEmpty() || r.rows[0].isEmpty() || r.rows[0][0].isNull()) {
            snapshot.state = DebugState::Finished;
            snapshot.line = 0;
            return;
        }
        const auto &row = r.rows[0];
        if (capabilities.backend == DebugBackend::Postgres) {
            snapshot.sourceKey = row[0].toString();
            snapshot.line = qMax(0, row.value(1).toInt() - 1);
            snapshot.routine = row.value(2).toString();
        } else if (capabilities.backend == DebugBackend::OpenGauss) {
            snapshot.sourceKey = row[0].toString();
            snapshot.routine = row.value(1).toString();
            snapshot.line = row.value(2).toInt();
        } else {
            // status, line, terminated, reason, owner, name, is_exception
            checkStatus(row[0].toString(), "执行控制");
            snapshot.line = row.value(1).toInt();
            snapshot.schema = row.value(4).toString();
            snapshot.routine = row.value(5).toString();
            snapshot.sourceKey = snapshot.schema + "." + snapshot.routine;
            if (row.value(2).toInt() != 0) {
                snapshot.state = DebugState::Finished;
                snapshot.line = 0;
                return;
            }
            if (truth(row.value(6))) {
                snapshot.error = "服务器在当前语句抛出运行时异常；可检查变量，"
                                 "继续进入异常处理器或停止。";
            }
        }
        snapshot.state =
            snapshot.line > 0 ? DebugState::Paused : DebugState::Finished;
    }
    QueryResult waitForTargetEvent(const QString &sql,
                                   const Cancellation &cancel) {
        if (!targetResult)
            return checked(*control, sql, cancel);
        // A routine invoked from SQL can finish without a final event from
        // DBMS_DEBUG or DBE_PLDEBUGGER. We can end the wait once our target
        // has completed, then report its actual result during cleanup.
        const auto result = targetResult;
        const auto queryCancel = cancellation();
        std::mutex mutex;
        std::condition_variable wake;
        bool finished = false;
        std::thread monitor([&] {
            std::unique_lock<std::mutex> lock(mutex);
            while (!finished) {
                if (cancel->load()) {
                    queryCancel->store(true);
                    return;
                }
                if (result->done.load()) {
                    if (!wake.wait_for(lock, std::chrono::milliseconds(100),
                                       [&] { return finished; }))
                        queryCancel->store(true);
                    return;
                }
                wake.wait_for(lock, std::chrono::milliseconds(5),
                              [&] { return finished; });
            }
        });
        QueryResult reply;
        std::exception_ptr error;
        try {
            reply = checked(*control, sql, queryCancel);
        } catch (...) {
            error = std::current_exception();
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            finished = true;
        }
        wake.notify_one();
        monitor.join();
        if (result->done.load() && !cancel->load())
            return {};
        if (error)
            std::rethrow_exception(error);
        return reply;
    }
    QueryResult oracleAdvance(const QString &action,
                              const Cancellation &cancel) {
        const auto sql = oracleCursor(
            "r DBMS_DEBUG.RUNTIME_INFO; s BINARY_INTEGER;",
            "s := " + action + ";",
            "SELECT s,r.line#,r.terminated,r.reason,r.program.owner,r.program."
            "name,CASE WHEN r.reason=DBMS_DEBUG.reason_exception THEN 1 "
            "ELSE 0 END FROM dual");
        return waitForTargetEvent(sql, cancel);
    }
    QString source(const DebugFrame &frame, const Cancellation &cancel) {
        const auto key = capabilities.backend == DebugBackend::Oracle
                             ? frame.schema + "." + frame.routine
                             : frame.key;
        if (sourceCache.contains(key))
            return sourceCache[key];
        QString text;
        if (capabilities.backend == DebugBackend::Postgres)
            text = scalar(*control,
                          pg("pldbg_get_source", num() + "," + oid(frame.key)),
                          cancel, {1, 1024 * 1024, 1024 * 1024});
        else if (capabilities.backend == DebugBackend::OpenGauss) {
            auto rows = checked(*control,
                                "SELECT * FROM dbe_pldebugger.info_code(" +
                                    oid(frame.key) + ")",
                                cancel, {50000, 1024 * 1024, 65536});
            for (const auto &row : rows.rows) {
                int line = row.value(0).toInt();
                while (text.count('\n') < line - 1)
                    text += '\n';
                text += row.value(1).toString() + '\n';
            }
        } else {
            auto rows =
                checked(*control,
                        "SELECT text FROM all_source WHERE owner=" +
                            lit(frame.schema, K::Oracle) +
                            " AND name=" + lit(frame.routine, K::Oracle) +
                            " AND type IN ('PROCEDURE','FUNCTION','PACKAGE "
                            "BODY') ORDER BY line",
                        cancel, {50000, 1024 * 1024, 65536});
            for (const auto &row : rows.rows)
                text += row[0].toString();
        }
        if (text.toUtf8().size() > 1024 * 1024)
            fail("调试源码超过 1 MB 上限");
        if (sourceCache.size() >= 64)
            sourceCache.clear();
        sourceCache[key] = text;
        return text;
    }
    DebugVariable oracleValue(QString name, int frame,
                              const Cancellation &cancel) {
        DebugVariable v;
        v.name = name;
        const auto selectedFrame = std::find_if(snapshot.frames.cbegin(), snapshot.frames.cend(),
            [frame](const auto& candidate) { return candidate.index == frame; });
        if (selectedFrame == snapshot.frames.cend()) {
            v.error = "所选 Oracle 调用帧已不可用";
            return v;
        }
        auto r = checked(
            *control,
            oracleCursor("s BINARY_INTEGER; v VARCHAR2(32767); n BINARY_INTEGER := 0;",
                         "s := DBMS_DEBUG.GET_VALUE(" + lit(name, K::Oracle) +
                             "," + QString::number(selectedFrame->engineFrame) + ",v); "
                             "IF s=DBMS_DEBUG.error_nullvalue THEN n:=1; END IF;",
                         "SELECT s,v,n FROM dual"),
            cancel);
        if (r.rows.isEmpty()) {
            v.error = "不可用";
            return v;
        }
        v.value = r.rows[0].value(1).toString();
        v.isNull = truth(r.rows[0].value(2));
        if (r.rows[0][0].toInt() != 0 && !v.isNull)
            v.error = "不可用（DBMS_DEBUG " + r.rows[0][0].toString() + "）";
        if (v.isNull)
            v.value = "NULL";
        return v;
    }
    DebugVariable evaluate(const QString &expression,
                           const Cancellation &cancel) {
        for (const auto &v : snapshot.variables)
            if (v.name.compare(expression, Qt::CaseInsensitive) == 0) {
                auto out = v;
                out.name = expression;
                return out;
            }
        if (capabilities.backend == DebugBackend::Oracle &&
            QRegularExpression(
                "^[\\p{L}_][\\p{L}\\p{N}_.$#]*(?:\\([0-9]+\\))?$")
                .match(expression)
                .hasMatch())
            return oracleValue(expression, selected, cancel);
        DebugVariable out;
        out.name = expression;
        out.type = "表达式（暂停快照）";
        if (expression.trimmed().isEmpty() || expression.size() > 4096) {
            out.error = "表达式为空或超过 4096 字符";
            return out;
        }
        // Evaluate on the control connection with typed literal snapshots,
        // never execute a textual variable name against an unrelated server
        // table.
        const auto bytes = expression.toUtf8();
        auto lexed = sql::lex(bytes.toStdString(),
                              capabilities.backend == DebugBackend::Oracle
                                  ? sql::Dialect::Oracle
                                  : sql::Dialect::PostgreSQL);
        if (!lexed.diagnostics.empty()) {
            out.error = "表达式词法无效";
            return out;
        }
        QByteArray rewritten = bytes;
        for (auto it = lexed.tokens.rbegin(); it != lexed.tokens.rend(); ++it) {
            const auto token = bytes.mid(it->begin, it->end - it->begin);
            if (token == ";" || it->kind == sql::TokenKind::Comment) {
                out.error = "监视只允许单个 SQL 表达式";
                return out;
            }
            if (it->kind != sql::TokenKind::Word &&
                it->kind != sql::TokenKind::Identifier)
                continue;
            auto name = QString::fromUtf8(token);
            if (name.startsWith('"')) {
                name = name.mid(1, name.size() - 2);
                name.replace("\"\"", "\"");
            }
            for (const auto &v : snapshot.variables)
                if (v.name.compare(name, Qt::CaseInsensitive) == 0) {
                    if (!v.error.isEmpty() || v.stale) {
                        out.error = "变量不可用：" + v.name;
                        return out;
                    }
                    QString replacement =
                        v.isNull ? "NULL" : lit(v.value, profile.driver);
                    // Types originate from the server's format_type / source
                    // lexer.
                    if (!v.type.isEmpty() &&
                        QRegularExpression("^[\\p{L}\\p{N}_ .\"\\[\\](),%]+$")
                            .match(v.type)
                            .hasMatch()) {
                        auto type = v.type;
                        if (type == "PLS_INTEGER" || type == "BINARY_INTEGER")
                            type = "NUMBER";
                        replacement =
                            "CAST(" + replacement + " AS " + type + ")";
                    }
                    rewritten.replace(it->begin, it->end - it->begin,
                                      ("(" + replacement + ")").toUtf8());
                    break;
                }
        }
        try {
            const auto suffix = usesOracleSql(profile.driver) ? " FROM dual" : "";
            auto r = checked(*control,
                             "SELECT (" + QString::fromUtf8(rewritten) + ")" +
                                 suffix,
                             cancel, {1, 65536, 32768});
            if (r.rows.isEmpty())
                out.error = "表达式没有返回值";
            else {
                out.isNull = r.rows[0][0].isNull();
                out.value = out.isNull ? "NULL" : r.rows[0][0].toString();
            }
        } catch (const std::exception &e) {
            out.error = QString::fromUtf8(e.what());
        }
        return out;
    }
    void collect(int frame, const Cancellation &cancel) {
        if (snapshot.state != DebugState::Paused)
            return;
        const auto old = snapshot.variables;
        snapshot.variables.clear();
        snapshot.frames.clear();
        if (capabilities.backend == DebugBackend::Postgres) {
            // Execution always continues from frame 0; selected frames affect
            // inspection only.
            auto stack =
                checked(*control, pg("pldbg_get_stack", num()), cancel);
            for (const auto &row : stack.rows)
                snapshot.frames.push_back({row.value(0).toInt(),
                                           row.value(3).toInt(),
                                           row.value(1).toString(),
                                           {},
                                           row.value(2).toString(),
                                           row.value(4).toString()});
            checked(
                *control,
                pg("pldbg_select_frame", num() + "," + QString::number(frame)),
                cancel);
            auto vars = checked(
                *control,
                QString(profile.driver==K::Oscar ?
                    "SELECT v.name,v.varclass,FORMAT_TYPE(v.dtype,NULL),v.value FROM " :
                    "SELECT v.name,v.varclass,v.dtype::regtype::text,v.value FROM ") +
                    api() + "pldbg_get_variables(" + num() + ") v",
                cancel);
            for (const auto &row : vars.rows) {
                DebugVariable v;
                v.name = row[0].toString();
                v.parameter = row[1].toString().toUpper() == "A";
                v.type = row[2].toString();
                v.isNull = row[3].isNull();
                v.value = v.isNull ? "NULL" : row[3].toString();
                snapshot.variables << v;
            }
        } else if (capabilities.backend == DebugBackend::OpenGauss) {
            auto stack = checked(
                *control, "SELECT * FROM dbe_pldebugger.backtrace()", cancel);
            for (const auto &row : stack.rows)
                snapshot.frames.push_back({row.value(0).toInt(),
                                           row.value(2).toInt(),
                                           row.value(1).toString(),
                                           {},
                                           row.value(4).toString(),
                                           {}});
            auto vars = checked(*control,
                                "SELECT * FROM dbe_pldebugger.info_locals(" +
                                    QString::number(frame) + ")",
                                cancel);
            for (const auto &row : vars.rows) {
                DebugVariable v;
                v.name = row[0].toString();
                v.type = row[1].toString();
                v.isNull = row[2].isNull();
                v.value = v.isNull ? "NULL" : row[2].toString();
                for (const auto &p : start.definition.parameters)
                    v.parameter |= p.name == v.name;
                snapshot.variables << v;
            }
        } else {
            auto stack = checked(
                *control,
                oracleCursor(
                    "b DBMS_DEBUG.BACKTRACE_TABLE; x SYS.dbms_debug_vc2coll := "
                    "SYS.dbms_debug_vc2coll(); i BINARY_INTEGER;",
                    "DBMS_DEBUG.PRINT_BACKTRACE(b); i := b.FIRST; WHILE i IS "
                    "NOT NULL LOOP x.EXTEND(4); x(x.COUNT-3):=TO_CHAR(i); x(x.COUNT-2):=b(i).owner; "
                    "x(x.COUNT-1):=b(i).name; x(x.COUNT):=TO_CHAR(b(i).line#); "
                    "i:=b.NEXT(i); END LOOP;",
                    "SELECT column_value FROM TABLE(x)"),
                cancel);
            if (stack.truncated || stack.cellTruncated || stack.rows.size() % 4)
                fail("Oracle 未返回完整调用栈");
            const int count = int(stack.rows.size()) / 4;
            for (int i = count - 1; i >= 0; --i) {
                const auto frameRow = i * 4;
                const int engineFrame = stack.rows[frameRow].value(0).toInt();
                if (engineFrame <= 0) fail("Oracle 返回了无效的调用帧");
                snapshot.frames.push_back({count - 1 - i,
                                           stack.rows[frameRow + 3].value(0).toInt(),
                                           stack.rows[frameRow + 2].value(0).toString(),
                                           stack.rows[frameRow + 1].value(0).toString(),
                                           {}, {}, engineFrame});
            }
        }
        if (!snapshot.frames.isEmpty() &&
            capabilities.backend == DebugBackend::Postgres) {
            snapshot.line = snapshot.frames.front().line;
            // Stack signatures include arguments; resolve stable identifiers
            // through the catalog for source-specific breakpoint management.
            for (auto &f : snapshot.frames) {
                auto identity = checked(
                    *control,
                    "SELECT n.nspname,p.proname FROM " + PostgresCatalogNames(profile.driver).object("proc") +
                    " p JOIN " + PostgresCatalogNames(profile.driver).object("namespace") +
                    " n ON n.oid=p.pronamespace WHERE p.oid=" +
                        oid(f.key),
                    cancel);
                if (!identity.rows.isEmpty()) {
                    f.schema = identity.rows[0][0].toString();
                    f.routine = identity.rows[0][1].toString();
                }
            }
            snapshot.routine = snapshot.frames.front().routine;
            snapshot.schema = snapshot.frames.front().schema;
        }
        auto current =
            std::find_if(snapshot.frames.cbegin(), snapshot.frames.cend(),
                         [&](const auto &f) { return f.index == frame; });
        if (current == snapshot.frames.cend()) {
            if (frame != 0)
                fail("所选调用帧已不可用");
            snapshot.frames.push_back({0,
                                       snapshot.line,
                                       snapshot.routine,
                                       snapshot.schema,
                                       snapshot.sourceKey,
                                       {}});
            current = snapshot.frames.cbegin();
        }
        const auto viewed = *current;
        selected = frame;
        snapshot.selectedFrame = frame;
        snapshot.source = source(viewed, cancel);
        // These fields describe the viewed source. Execution line remains frame
        // 0.
        snapshot.sourceKey = capabilities.backend == DebugBackend::Oracle
                                 ? viewed.schema + "." + viewed.routine
                                 : viewed.key;
        if (capabilities.backend == DebugBackend::Oracle) {
            const auto& target = start.definition.node;
            const auto sameRoutine = viewed.routine == target.object && viewed.schema == target.schema;
            auto candidates = discoverDebugVariables(
                snapshot.source, profile.driver, viewed.line,
                sameRoutine ? start.definition.parameters : QVector<CatalogNode>{});
            for (auto v : candidates) {
                auto value = oracleValue(v.name, frame, cancel);
                value.type = v.type;
                value.parameter = v.parameter;
                snapshot.variables << value;
            }
        }
        for (auto &v : snapshot.variables)
            if (capabilities.backend == DebugBackend::Postgres &&
                v.value == "NULL" && !v.isNull) {
                const QSet<QString> unambiguous = {
                    "smallint",
                    "integer",
                    "bigint",
                    "real",
                    "double precision",
                    "numeric",
                    "boolean",
                    "date",
                    "timestamp without time zone",
                    "timestamp with time zone"};
                if (unambiguous.contains(v.type))
                    v.isNull = true;
                else
                    v.error = "pldbgapi 返回 NULL 标记，不能区分 SQL "
                              "空值与文本 NULL；不参与表达式求值";
            }
        int compositeBudget = 512, compositeQueries = 0;
        for (auto &v : snapshot.variables)
            if (!v.isNull && v.error.isEmpty() && compositeBudget > 0) {
                QJsonDocument json;
                if (v.type.contains("json", Qt::CaseInsensitive))
                    json = QJsonDocument::fromJson(v.value.toUtf8());
                else if (capabilities.backend == DebugBackend::Postgres &&
                         v.type.endsWith("[]") && compositeQueries++ < 16) {
                    try {
                        auto value =
                            scalar(*control,
                                   "SELECT to_jsonb(CAST(" + lit(v.value) +
                                       " AS " + v.type + "))::text",
                                   cancel);
                        json = QJsonDocument::fromJson(value.toUtf8());
                    } catch (const std::exception &e) {
                        v.error =
                            "复合值展开失败：" + QString::fromUtf8(e.what());
                    }
                }
                if (json.isArray())
                    jsonChildren(v, json.array(), compositeBudget);
                else if (json.isObject())
                    jsonChildren(v, json.object(), compositeBudget);
            }
        // Upstream pldbgapi omits records entirely. Surface declared candidates
        // as unavailable rather than claiming a complete variable snapshot.
        if (capabilities.backend == DebugBackend::Postgres) {
            const auto candidates = discoverDebugVariables(
                snapshot.source, profile.driver, viewed.line);
            for (const auto &candidate : candidates)
                if (candidate.type.compare("record", Qt::CaseInsensitive) ==
                        0 &&
                    std::none_of(snapshot.variables.begin(),
                                 snapshot.variables.end(), [&](const auto &v) {
                                     return v.name == candidate.name;
                                 })) {
                    auto unavailable = candidate;
                    unavailable.error = "服务端 pldbgapi 未暴露 record "
                                        "字段；请使用日志追踪或显式输出";
                    snapshot.variables << unavailable;
                }
        }
        for (auto &v : snapshot.variables)
            for (const auto &before : old)
                if (before.name == v.name && before.type == v.type &&
                    !before.stale)
                    v.changed =
                        before.value != v.value || before.isNull != v.isNull;
        snapshot.watches.clear();
        for (const auto &expression : expressions)
            snapshot.watches << evaluate(expression, cancel);
    }
    bool breakpointAllowsPause(const Cancellation &cancel) {
        if (snapshot.state != DebugState::Paused || !snapshot.error.isEmpty())
            return true;
        const auto currentKey = snapshot.frames.isEmpty()
                                    ? snapshot.sourceKey
                                    : snapshot.frames.front().key;
        bool match = false;
        for (auto &b : breakpoints)
            if (b.enabled && b.line == snapshot.line &&
                (capabilities.backend == DebugBackend::Oracle
                     ? (b.routine == snapshot.routine &&
                        b.schema == snapshot.schema)
                     : b.key == currentKey)) {
                match = true;
                ++b.hits;
                if (b.hitCount > 0 && b.hits != b.hitCount)
                    continue;
                if (b.condition.trimmed().isEmpty())
                    return true;
                auto value = evaluate("CASE WHEN (" + b.condition +
                                          ") THEN 1 ELSE 0 END",
                                      cancel);
                if (!value.error.isEmpty()) {
                    snapshot.error =
                        "条件断点求值失败，保持暂停：" + value.error;
                    return true;
                }
                if (value.value == "1")
                    return true;
            }
        return !match;
    }
    void targetError() {
        if (!targetResult || !targetResult->done.load())
            return;
        std::lock_guard<std::mutex> lock(targetResult->mutex);
        if (!targetResult->result.error.isEmpty() &&
            snapshot.state != DebugState::Stopped) {
            snapshot.state = DebugState::Error;
            const auto targetError = targetResult->result.error;
            // Cleanup cancels the target after a control-side failure. That
            // cancellation must not hide the original attach / protocol error.
            const bool cleanupCancellation =
                targetError.contains("已停止") ||
                targetError.contains(
                    "canceling statement due to user request") ||
                targetError.contains("取消");
            if (snapshot.error.isEmpty())
                snapshot.error = targetError;
            else if (!cleanupCancellation &&
                     !snapshot.error.contains(targetError))
                snapshot.error += "\n目标会话：" + targetError;
            for (auto &v : snapshot.variables)
                v.stale = true;
            for (auto &v : snapshot.watches)
                v.stale = true;
        }
    }
    void cleanup(bool abort) {
        auto token = cancellation();
        const bool gauss = capabilities.backend == DebugBackend::OpenGauss;
        if (targetResult && (!abort || !gauss))
            targetResult->release.store(true);
        if (abort && targetCancel && !gauss)
            targetCancel->store(true);
        if (control && attached && control->healthy()) {
            try {
                if (abort) {
                    if (capabilities.backend == DebugBackend::Postgres)
                        checked(*control, pg("pldbg_abort_target", num()),
                                token);
                    else if (capabilities.backend == DebugBackend::Oracle)
                        oracleAdvance("DBMS_DEBUG.CONTINUE(r,DBMS_DEBUG.abort_"
                                      "execution,DBMS_DEBUG.info_getLineinfo)",
                                      token);
                    else {
                        // Abort while the target is still attached. Cancelling
                        // its query first can destroy the server message queue.
                        // A broken debugger must still have a bounded Stop.
                        std::mutex deadlineMutex;
                        std::condition_variable wake;
                        bool finished = false;
                        std::thread deadline([&] {
                            std::unique_lock<std::mutex> lock(deadlineMutex);
                            if (!wake.wait_for(lock, std::chrono::seconds(2),
                                               [&] { return finished; }))
                                token->store(true);
                        });
                        std::exception_ptr error;
                        try {
                            checked(*control, "SELECT dbe_pldebugger.abort()",
                                    token);
                        } catch (...) {
                            error = std::current_exception();
                        }
                        {
                            std::lock_guard<std::mutex> lock(deadlineMutex);
                            finished = true;
                        }
                        wake.notify_one();
                        deadline.join();
                        if (error)
                            std::rethrow_exception(error);
                    }
                }
                if (capabilities.backend == DebugBackend::Oracle)
                    checked(*control, "BEGIN DBMS_DEBUG.DETACH_SESSION; END;",
                            token);
            } catch (...) {
            }
        }
        if (abort && targetCancel)
            targetCancel->store(true);
        if (targetResult)
            targetResult->release.store(true);
        attached = false;
        // Closing listener releases global breakpoints, including when waiting
        // for an external target that never arrives.
        control.reset();
        if (target.joinable())
            target.join();
        installed.clear();
        serverBreakpoints.clear();
        session = listener = 0;
    }
};
DebugSession::DebugSession(ConnectionProfile p, Factory factory)
    : impl_(std::make_unique<Impl>()) {
    // Pauses are user-controlled; an ordinary query socket timeout must not
    // abort the target while the user inspects variables. Protocol waits have
    // their own timeout and both connections keep explicit cancellation tokens.
    p.advanced.readTimeout = 0;
    impl_->profile = std::move(p);
    impl_->factory =
        factory ? std::move(factory) : Factory(connectDebugDatabase);
}
DebugSession::~DebugSession() {
    try {
        impl_->cleanup(true);
    } catch (...) {
    }
}
DebugCapabilities DebugSession::inspect(const CatalogNode &n,
                                        const Cancellation &cancel,
                                        bool mysqlTestCopy) {
    auto &d = *impl_;
    if (d.attached)
        fail("已有活动调试会话");
    if (mysqlTestCopy) {
        d.mysql = std::make_unique<MySqlRoutineDebugger>(d.profile, d.factory);
        return d.mysql->inspect(n, cancel);
    }
    d.mysql.reset();
    auto local = debugCapabilities(d.profile.driver, d.profile.serverVersion);
    if (local.backend == DebugBackend::InterSystems) {
        if (!d.interSystems) d.interSystems=std::make_unique<InterSystemsDebugger>(d.profile,d.factory);
        return d.interSystems->inspect(n,cancel);
    }
    if (local.backend == DebugBackend::YashanDb) {
        if (!d.yashan) d.yashan = std::make_unique<YashanDebugger>(d.profile, d.factory);
        return d.yashan->inspect(n, cancel);
    }
    if (local.backend == DebugBackend::Dameng) {
        if (!d.dameng) d.dameng = std::make_unique<DamengDebugger>(d.profile);
        return d.dameng->inspect(n,cancel);
    }
    if (local.backend == DebugBackend::None) {
        // L3 must not open a connection merely to rediscover a known
        // limitation.
        local.checks.push_back(
            {"交互式调试接口", local.summary, {}, false, true});
        d.capabilities = local;
        return local;
    }
    auto connection=d.profile;
    if (connection.driver==K::Oscar) {
        connection.advanced.initialSql.clear();
        connection.advanced.readTimeout=60;
    }
    d.control = d.factory(connection);
    d.capabilities = inspectDebugEnvironment(*d.control, d.profile, n, cancel);
    return d.capabilities;
}
DebugSnapshot DebugSession::start(const DebugStart &start,
                                  QVector<DebugBreakpoint> breakpoints,
                                  QStringList expressions,
                                  const Cancellation &cancel,
                                  const Cancellation &targetCancel) {
    auto &d = *impl_;
    if (d.mysql)
        return d.mysql->start(start, std::move(breakpoints), cancel,
                              targetCancel);
    if (d.dameng) return d.dameng->start(start,breakpoints,expressions,cancel,targetCancel);
    if (d.interSystems) return d.interSystems->start(start,breakpoints,expressions,cancel,targetCancel);
    if (d.yashan) return d.yashan->start(start,breakpoints,expressions,cancel);
    if (d.attached || d.target.joinable())
        fail("请先结束当前调试会话");
    if (!d.control || !d.capabilities.ready)
        fail("请先完成并通过环境检查");
    if (start.invocation.toUtf8().size() > 256 * 1024)
        fail("调用 SQL 超过 256 KB");
    if (expressions.size() > 128)
        fail("最多支持 128 个监视表达式");
    if (start.inContext && !d.capabilities.context)
        fail("当前适配器不支持上下文附加");
    d.start = start;
    QString targetOid=start.definition.node.key;
    if (d.profile.driver==K::Oscar) {
        const auto current=readSourceDefinition(*d.control,d.profile,start.definition.node,cancel);
        targetOid=oid(current.creationContext.value("oscarOid").toString());
        if (current.sql!=start.definition.sql || targetOid!=start.definition.creationContext.value("oscarOid").toString())
            fail("神通例程已变化，请重新读取源码后启动调试。");
    }
    d.snapshot = {};
    d.snapshot.state = DebugState::Starting;
    d.snapshot.routine = start.definition.node.object;
    d.snapshot.schema = start.definition.node.schema;
    d.expressions = std::move(expressions);
    d.breakpoints = std::move(breakpoints);
    d.targetCancel = targetCancel;
    d.sourceCache.clear();
    d.targetResult.reset();
    try {
        const auto backend = d.capabilities.backend;
        if (backend == DebugBackend::Postgres) {
            if (d.profile.driver!=K::Oscar)
                checked(*d.control, "SET statement_timeout=60000", cancel);
            d.listener =
                scalar(*d.control, d.pg("pldbg_create_listener", {}), cancel)
                    .toInt();
            if (d.listener <= 0)
                fail("无法创建调试监听器");
            d.session = d.listener;
            int wantedPid = start.targetPid;
            std::shared_ptr<std::promise<void>> launch;
            if (!start.inContext) {
                auto initialized = std::make_shared<std::promise<int>>();
                auto ready = initialized->get_future();
                launch = std::make_shared<std::promise<void>>();
                auto gate = launch->get_future();
                auto result = std::make_shared<Impl::TargetResult>();
                d.targetResult = result;
                auto factory = d.factory;
                auto profile = d.profile;
                if (profile.driver==K::Oscar) profile.advanced.initialSql.clear();
                auto invocation = start.invocation;
                d.target = std::thread([result, initialized,
                                        gate = std::move(gate), factory,
                                        profile, invocation,
                                        targetCancel]() mutable {
                    bool prepared = false;
                    try {
                        auto db = factory(profile);
                        if (profile.driver==K::Oscar) {
                            const auto tx=db->transaction(TransactionAction::Begin,targetCancel);
                            if (!tx.error.isEmpty() || tx.cancelled)
                                fail(tx.cancelled ? QString("调试已停止") : tx.error);
                        } else checked(*db, "BEGIN", targetCancel);
                        const auto pid =
                            scalar(*db, profile.driver==K::Oscar ? QString("SELECT CURRENT_SESSION_ID()") :
                                "SELECT " + PostgresCatalogNames(profile.driver).object("backend_pid") + "()", targetCancel)
                                .toInt();
                        initialized->set_value(pid);
                        prepared = true;
                        gate.get();
                        if (targetCancel->load())
                            fail("调试已停止");
                        auto r = checked(*db, invocation, targetCancel);
                        if (profile.driver==K::Oscar) {
                            const auto tx=db->transaction(TransactionAction::Rollback,cancellation());
                            if (!tx.error.isEmpty() || tx.cancelled) fail("未能确认目标会话已回滚。");
                        } else checked(*db, "ROLLBACK", cancellation());
                        {
                            std::lock_guard<std::mutex> lock(result->mutex);
                            result->result = std::move(r);
                        }
                    } catch (...) {
                        if (!prepared)
                            initialized->set_exception(
                                std::current_exception());
                        try {
                            throw;
                        } catch (const std::exception &e) {
                            std::lock_guard<std::mutex> lock(result->mutex);
                            result->result.error = QString::fromUtf8(e.what());
                        }
                    }
                    result->done.store(true);
                });
                wantedPid = ready.get();
                if (wantedPid <= 0)
                    fail("无法取得独立目标会话 PID");
            }
            // Direct debugging only intercepts our own target connection.
            auto r = checked(
                *d.control,
                d.pg("pldbg_set_global_breakpoint",
                     QString::number(d.listener) + "," +
                         oid(targetOid) + ",-1," +
                         (wantedPid > 0 ? QString::number(wantedPid) : "NULL")),
                cancel);
            if (r.rows.isEmpty() || !truth(r.rows[0][0]))
                fail("服务器拒绝入口断点 / 调试连接配额已满");
            if (launch)
                launch->set_value();
            const auto targetPid = scalar(*d.control,
                                          d.pg("pldbg_wait_for_target",
                                               QString::number(d.listener)),
                                          cancel)
                                       .toInt();
            if (targetPid <= 0)
                fail("等待目标超时或目标例程未进入调试");
            if (d.profile.driver==K::Oscar && targetPid!=wantedPid)
                fail("神通监听器返回了不同的会话标识，已停止调试。");
            d.attached = true;
            d.location(checked(*d.control,
                               d.pg("pldbg_wait_for_breakpoint", d.num()),
                               cancel));
        } else if (backend == DebugBackend::Oracle ||
                   backend == DebugBackend::OpenGauss) {
            QString attachId = start.attachId, attachNode = start.attachNode;
            int attachPort = start.attachPort;
            if (!start.inContext) {
                auto init = std::make_shared<std::promise<QueryResult>>();
                auto future = init->get_future();
                auto go = std::make_shared<std::promise<void>>();
                auto gate = go->get_future();
                auto result = std::make_shared<Impl::TargetResult>();
                d.targetResult = result;
                auto factory = d.factory;
                auto profile = d.profile;
                auto invocation = start.invocation;
                auto key = start.definition.node.key;
                d.target = std::thread([result, init, gate = std::move(gate),
                                        factory, profile, invocation, key,
                                        backend, targetCancel]() mutable {
                    bool initialized = false;
                    try {
                        auto db = factory(profile);
                        QueryResult setup;
                        if (backend == DebugBackend::Oracle) {
                            setup = checked(
                                *db,
                                oracleCursor(
                                    "v VARCHAR2(256); s BINARY_INTEGER;",
                                    "s:=DBMS_DEBUG.SET_TIMEOUT(60); "
                                    "DBMS_DEBUG.SET_TIMEOUT_BEHAVIOUR(DBMS_"
                                    "DEBUG.abort_on_timeout); "
                                    "v:=DBMS_DEBUG.INITIALIZE; "
                                    "DBMS_DEBUG.DEBUG_ON;",
                                    "SELECT v FROM dual"),
                                targetCancel);
                        } else {
                            checked(*db, "BEGIN", targetCancel);
                            setup = checked(
                                *db,
                                "SELECT * FROM dbe_pldebugger.turn_on(" +
                                    oid(key) + ")",
                                targetCancel);
                        }
                        init->set_value(setup);
                        initialized = true;
                        gate.get();
                        if (targetCancel->load())
                            fail("调试已停止");
                        if (backend == DebugBackend::OpenGauss) {
                            QueryResult r;
                            try {
                                r = checked(*db, invocation, targetCancel);
                            } catch (const std::exception &e) {
                                r.error = QString::fromUtf8(e.what());
                            }
                            {
                                std::lock_guard<std::mutex> lock(result->mutex);
                                result->result = std::move(r);
                            }
                            // Complete the target transaction before awaiting
                            // the controller's final event, but keep the
                            // session itself alive until that event is
                            // consumed.
                            checked(*db, "ROLLBACK", cancellation());
                            result->done.store(true);
                            // DBE_PLDEBUGGER publishes its final event through
                            // this session. Keep it alive until the controller
                            // consumes completion, then close.
                            while (!result->release.load() &&
                                   !targetCancel->load())
                                std::this_thread::sleep_for(
                                    std::chrono::milliseconds(5));
                        } else {
                            auto r = checked(*db, invocation, targetCancel);
                            checked(*db, "ROLLBACK", cancellation());
                            std::lock_guard<std::mutex> lock(result->mutex);
                            result->result = std::move(r);
                        }
                    } catch (...) {
                        if (!initialized)
                            init->set_exception(std::current_exception());
                        try {
                            throw;
                        } catch (const std::exception &e) {
                            std::lock_guard<std::mutex> lock(result->mutex);
                            result->result.error = QString::fromUtf8(e.what());
                        }
                    }
                    result->done.store(true);
                });
                QueryResult setup;
                try {
                    setup = future.get();
                    if (setup.rows.isEmpty())
                        fail("目标会话未返回附加信息");
                    if (backend == DebugBackend::Oracle)
                        attachId = setup.rows[0][0].toString();
                    else {
                        attachNode = setup.rows[0][0].toString();
                        attachPort = setup.rows[0].value(1).toInt();
                    }
                    if (backend == DebugBackend::Oracle) {
                        checked(*d.control,
                                "BEGIN DBMS_DEBUG.ATTACH_SESSION(" +
                                    lit(attachId, K::Oracle) + "); END;",
                                cancel);
                        d.attached = true;
                        d.setBreakpoints(d.breakpoints, cancel);
                    }
                    go->set_value();
                } catch (...) {
                    targetCancel->store(true);
                    try {
                        go->set_value();
                    } catch (...) {
                    }
                    throw;
                }
            }
            if (backend == DebugBackend::Oracle) {
                checked(*d.control,
                        "DECLARE s BINARY_INTEGER; BEGIN "
                        "s:=DBMS_DEBUG.SET_TIMEOUT(60); END;",
                        cancel);
                if (start.inContext) {
                    if (attachId.isEmpty())
                        fail("请填写外部会话 DBMS_DEBUG.INITIALIZE 返回的调试 "
                             "ID");
                    checked(*d.control,
                            "BEGIN DBMS_DEBUG.ATTACH_SESSION(" +
                                lit(attachId, K::Oracle) + "); END;",
                            cancel);
                    d.attached = true;
                    d.setBreakpoints(d.breakpoints, cancel);
                }
                auto event = d.oracleAdvance(
                    "DBMS_DEBUG.SYNCHRONIZE(r,DBMS_DEBUG.info_getLineinfo+DBMS_"
                    "DEBUG.info_getStackDepth)",
                    cancel);
                d.location(event);
                for (int entrySteps = 0;
                     entrySteps < 64 &&
                     (d.snapshot.state != DebugState::Paused ||
                      d.snapshot.routine != start.definition.node.object);
                     ++entrySteps) {
                    if (event.rows.isEmpty() ||
                        event.rows[0].value(2).toInt() != 0)
                        break;
                    event = d.oracleAdvance(
                        "DBMS_DEBUG.CONTINUE(r,DBMS_DEBUG.break_any_call+DBMS_"
                        "DEBUG.break_exception,DBMS_DEBUG.info_getLineinfo+"
                        "DBMS_DEBUG.info_getStackDepth)",
                        cancel);
                    d.location(event);
                    if (!d.snapshot.error.isEmpty())
                        break;
                }
            } else {
                if (attachNode.isEmpty() || attachPort < 0)
                    fail("请填写 turn_on 返回的节点和端口");
                // The target and control sessions enter the JDBC bridge on
                // different threads. attach is not a blocking listener API.
                for (int attempt = 0;; ++attempt) {
                    try {
                        d.location(
                            checked(*d.control,
                                    "SELECT * FROM dbe_pldebugger.attach(" +
                                        lit(attachNode) + "," +
                                        QString::number(attachPort) + ")",
                                    cancel));
                        d.attached = true;
                        break;
                    } catch (const std::exception &e) {
                        const auto error = QString::fromUtf8(e.what());
                        if (cancel->load() || attempt >= 249 ||
                            !error.contains(
                                "procedure is not running in expected way",
                                Qt::CaseInsensitive) ||
                            (d.targetResult && d.targetResult->done.load()))
                            throw;
                        std::this_thread::sleep_for(
                            std::chrono::milliseconds(20));
                    }
                }
            }
        } else
            fail("当前数据库没有内置交互调试适配器");
        if (d.snapshot.state == DebugState::Finished) {
            d.cleanup(false);
            d.targetError();
            return d.snapshot;
        }
        d.setBreakpoints(d.breakpoints, cancel);
        d.collect(0, cancel);
        if (!d.breakpointAllowsPause(cancel))
            return advance(DebugCommand::Continue, cancel);
        d.targetError();
        return d.snapshot;
    } catch (const std::exception &e) {
        d.snapshot.error = QString::fromUtf8(e.what());
        d.snapshot.state = DebugState::Error;
        d.cleanup(true);
        d.targetError();
        return d.snapshot;
    }
}
DebugSnapshot DebugSession::advance(DebugCommand command,
                                    const Cancellation &cancel) {
    auto &d = *impl_;
    if (d.mysql)
        return d.mysql->advance(command, cancel);
    if (d.dameng) return d.dameng->advance(command,cancel);
    if (d.interSystems) return d.interSystems->advance(command,cancel);
    if (d.yashan) return d.yashan->advance(command,cancel);
    if (!d.attached || d.snapshot.state != DebugState::Paused)
        fail("只有暂停的活动会话可以继续");
    try {
        const auto oldDepth = d.snapshot.frames.size();
        int iterations = 0;
        d.snapshot.error.clear();
        for (;;) {
            if (cancel->load())
                fail("调试操作已停止");
            if (++iterations > 10000)
                fail("自动继续超过 10000 次暂停；请检查断点条件或命中次数");
            if (d.capabilities.backend == DebugBackend::Postgres) {
                checked(*d.control, d.pg("pldbg_select_frame", d.num() + ",0"),
                        cancel);
                const auto function =
                    command == DebugCommand::Continue   ? "pldbg_continue"
                    : command == DebugCommand::StepInto ? "pldbg_step_into"
                                                        : "pldbg_step_over";
                d.location(
                    checked(*d.control, d.pg(function, d.num()), cancel));
            } else if (d.capabilities.backend == DebugBackend::OpenGauss) {
                const auto function =
                    command == DebugCommand::Continue   ? "continue"
                    : command == DebugCommand::StepInto ? "step"
                    : command == DebugCommand::StepOver ? "next"
                                                        : "finish";
                d.location(d.waitForTargetEvent(
                    QString("SELECT * FROM dbe_pldebugger.") + function + "()",
                    cancel));
            } else {
                const auto flag = command == DebugCommand::Continue ? "0"
                                  : command == DebugCommand::StepInto
                                      ? "DBMS_DEBUG.break_any_call"
                                  : command == DebugCommand::StepOver
                                      ? "DBMS_DEBUG.break_next_line"
                                      : "DBMS_DEBUG.break_any_return";
                d.location(d.oracleAdvance(
                    "DBMS_DEBUG.CONTINUE(r," + QString(flag) +
                        "+DBMS_DEBUG.break_exception,DBMS_DEBUG.info_"
                        "getLineinfo+DBMS_DEBUG.info_getStackDepth)",
                    cancel));
            }
            if (d.snapshot.state == DebugState::Finished) {
                d.cleanup(false);
                d.targetError();
                return d.snapshot;
            }
            d.collect(0, cancel);
            // PostgreSQL has no native step-out; advance over statements until
            // the current frame returns, while still respecting breakpoints.
            const bool allowed = d.breakpointAllowsPause(cancel);
            if (command == DebugCommand::StepOut &&
                d.capabilities.backend == DebugBackend::Postgres &&
                d.snapshot.frames.size() >= oldDepth) {
                bool bp = false;
                for (const auto &b : d.breakpoints)
                    bp |= b.enabled && b.line == d.snapshot.line &&
                          !d.snapshot.frames.isEmpty() &&
                          b.key == d.snapshot.frames[0].key;
                if (!bp || !allowed)
                    continue;
            }
            if (command != DebugCommand::Continue || allowed)
                break;
        }
        return d.snapshot;
    } catch (const std::exception &e) {
        const auto message = QString::fromUtf8(e.what());
        if (d.capabilities.backend == DebugBackend::Postgres &&
            message.contains("debugger connection terminated") &&
            !cancel->load()) {
            d.cleanup(false);
            d.snapshot.state = DebugState::Finished;
            d.snapshot.line = 0;
            d.snapshot.error.clear();
            d.targetError();
            if (!d.targetResult)
                d.snapshot.output = "外部目标已退出调试。调用结果及运行时错误请"
                                    "在原调用会话中核对。";
            return d.snapshot;
        }
        d.snapshot.error = message;
        d.snapshot.state = DebugState::Error;
        for (auto &v : d.snapshot.variables)
            v.stale = true;
        for (auto &v : d.snapshot.watches)
            v.stale = true;
        d.cleanup(true);
        d.targetError();
        return d.snapshot;
    }
}
DebugSnapshot DebugSession::refresh(int frame,
                                    QVector<DebugBreakpoint> breakpoints,
                                    QStringList expressions,
                                    const Cancellation &cancel) {
    auto &d = *impl_;
    if (d.mysql)
        return d.mysql->refresh(std::move(breakpoints));
    if (d.dameng) return d.dameng->refresh(frame,breakpoints,expressions,cancel);
    if (d.interSystems) return d.interSystems->refresh(frame,breakpoints,expressions,cancel);
    if (d.yashan) return d.yashan->refresh(frame,breakpoints,expressions,cancel);
    if (d.snapshot.state != DebugState::Paused || !d.attached)
        fail("调试未暂停");
    if (expressions.size() > 128)
        fail("最多 128 个监视表达式");
    d.expressions = std::move(expressions);
    d.setBreakpoints(std::move(breakpoints), cancel);
    d.collect(frame, cancel);
    return d.snapshot;
}
DebugSnapshot DebugSession::stop() {
    auto &d = *impl_;
    if (d.mysql)
        return d.mysql->stop();
    if (d.dameng) return d.dameng->stop();
    if (d.interSystems) return d.interSystems->stop();
    if (d.yashan) return d.yashan->stop();
    d.snapshot.state = DebugState::Stopped;
    d.cleanup(true);
    for (auto &v : d.snapshot.variables)
        v.stale = true;
    for (auto &v : d.snapshot.watches)
        v.stale = true;
    return d.snapshot;
}
std::optional<DebugSnapshot> DebugSession::heartbeat() {
    auto &d = *impl_;
    if (d.mysql) {
        auto snapshot = d.mysql->heartbeat();
        if (snapshot.state != DebugState::Paused)
            return snapshot;
    }
    if (d.dameng) return d.dameng->heartbeat();
    if (d.interSystems) return d.interSystems->heartbeat();
    if (d.yashan) return {};
    if (d.attached && d.snapshot.state == DebugState::Paused &&
        d.capabilities.backend == DebugBackend::Oracle)
        checked(*d.control, "BEGIN DBMS_DEBUG.PING; END;", cancellation());
    return std::nullopt;
}
} // namespace quesail
