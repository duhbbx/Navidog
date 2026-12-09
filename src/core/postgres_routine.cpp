#include "quesail/postgres_routine.hpp"
#include "quesail/package_design.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/source_design.hpp"
#include "postgres_catalog_names.hpp"
#include "dolt_catalog.hpp"
#include "jdbc_catalog.hpp"
#include "quesail/database_sql.hpp"
#include <QRegularExpression>
#include <algorithm>

namespace quesail {
namespace {
constexpr auto engine = DatabaseKind::PostgreSQL;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString ident(const QString& value, DatabaseKind driver = engine) {
    if (value.isEmpty() || value.toUtf8().size() > 63 || value.contains(QChar(0)))
        fail("PostgreSQL 对象或参数名称无效。");
    return quoteIdentifier(value, driver == DatabaseKind::HighGo ? DatabaseKind::IvorySql : driver);
}

QString quoted(const QString& schema, const QString& object, DatabaseKind driver = engine) {
    return ident(schema, driver) + '.' + ident(object, driver);
}

QueryResult read(Database& db, const QString& sql, const Cancellation& cancel,
                 const QVector<QVariant>& arguments = {}, int maxRows = 2) {
    if (cancel->load()) fail("操作已停止。");
    const QueryLimits limits{maxRows, 2*1024*1024, 1048576};
    const auto result = arguments.isEmpty() ? db.execute(sql, limits, cancel) : db.executeBound(sql, arguments, limits, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("例程目录超过完整读取上限。");
    return result;
}

QString targetsDatabase(const ConnectionProfile& profile, const CatalogNode& node) {
    return scopeDatabase(profile,node).database;
}

QString oidText(const QString& key) {
    bool ok = false;
    const auto id = key.toUInt(&ok);
    if (!ok || id == 0) fail("请从目录重新选择带精确签名的例程。");
    return QString::number(id);
}

QString valueSql(const QVariant& value, DatabaseKind driver) {
    if (!value.isValid() || value.isNull()) return "NULL";
    if (value.userType() == QMetaType::QByteArray)
        return PostgresCatalogNames(driver).builtin("decode") + "('" + QString::fromLatin1(value.toByteArray().toHex()) + "','hex')";
    auto text = value.toString();
    text.replace("\\","\\\\").replace("'","''");
    return "E'" + text + "'";
}

struct Call {
    QString boundSql, preview;
    QVector<QVariant> values;
};

Call plan(const SourceDefinition& definition, const QHash<int,JdbcRoutineArgument>& arguments) {
    const auto& node = definition.node;
    const auto procedure = node.kind == "procedure";
    if (definition.creationContext.contains("pgCallUnavailable"))
        fail(definition.creationContext.value("pgCallUnavailable").toString());
    if (!definition.exists || (!procedure && node.kind != "function") ||
        isSystemCatalogNode(engine,node) || !definition.creationContext.contains("pgCallOverloaded"))
        fail("请选择已读取完整 PostgreSQL 参数签名的用户例程。");
    const auto driver = definition.creationContext.value("ivoryCallIdentifiers").toBool() ? DatabaseKind::IvorySql :
        definition.creationContext.contains("pgCallDriver") ?
            static_cast<DatabaseKind>(definition.creationContext.value("pgCallDriver").toInt()) : engine;
    const bool generic=definition.creationContext.value("pgGenericJdbc").toBool();
    const bool jdbc=generic || definition.creationContext.value("openGaussCall").toBool() || usesPostgresJdbcBindings(driver);
    if (isSystemCatalogNode(driver,node)) fail("系统对象不能从此入口执行。");
    const auto target=isPackageMember(node)
        ? quoted(node.schema,node.tableProperties.value("packageName").toString(),driver)+'.'+ident(node.object,driver)
        : quoted(node.schema,node.object,driver);
    const bool overloaded = definition.creationContext.value("pgCallOverloaded").toBool();
    const bool named=definition.creationContext.value("polarMemberNamedCall").toBool();
    QStringList bound, preview;
    Call result;
    bool omitted = false, variadic = false;
    qsizetype bytes = 0;
    for (int index = 0; index < definition.parameters.size(); ++index) {
        const auto& parameter = definition.parameters.at(index);
        const auto mode = parameter.tableProperties.value("pgArgMode").toString();
        if (mode == "t" || (mode == "o" && !procedure)) continue;
        if (mode != "i" && mode != "o" && mode != "b" && mode != "v")
            fail("服务器返回了未知的 PostgreSQL 参数模式。");
        const auto argument = arguments.value(index);
        if (mode != "o" && argument.mode == JdbcRoutineArgumentMode::Default) {
            if (overloaded || mode == "v" || !parameter.tableProperties.value("defaulted").toBool())
                fail("此参数需要明确的值。重载调用必须提供全部输入参数。");
            omitted = true;
            continue;
        }
        if (omitted || variadic) fail("只可省略末尾带默认值的参数。");
        if (parameter.tableProperties.value("pgPseudoType").toBool())
            fail("此例程的多态或专用参数需要通过原生 SQL 调用。");
        const auto schema = parameter.tableProperties.value("pgArgTypeSchema").toString();
        const auto name = parameter.tableProperties.value("pgArgTypeName").toString();
        const auto cast = "::" + quoted(schema,name,driver) +
            (parameter.tableProperties.value("pgArgArray").toBool() ? "[]" : "");
        if (named && (parameter.name.startsWith('$') || mode=="v"))
            fail("此重载需要具名参数，请用原生 SQL 指定完整签名。");
        const auto prefix=named ? ident(parameter.name,driver)+" => " : mode=="v" ? "VARIADIC " : QString{};
        variadic = mode == "v";
        if (mode == "o") {
            bound << prefix+"NULL"+cast;
            preview << prefix+"NULL"+cast;
            continue;
        }
        QVariant value;
        if (argument.mode == JdbcRoutineArgumentMode::Value) {
            const auto text = argument.text.isNull() ? QStringLiteral("") : argument.text;
            const auto length = text.toUtf8().size();
            bytes += length;
            if (length > 1024*1024 || bytes > 4*1024*1024 || text.contains(QChar(0)))
                fail("参数包含空字符或超过调用大小上限。");
            if (schema.compare(PostgresCatalogNames(driver).schema,Qt::CaseInsensitive)==0 && name.compare("bytea",Qt::CaseInsensitive)==0 && !parameter.tableProperties.value("pgArgArray").toBool()) {
                static const QRegularExpression hex(R"(\A(?:[0-9a-fA-F]{2})*\z)");
                if (!hex.match(text).hasMatch()) fail("bytea 参数需要偶数位十六进制字符。");
                value = text.isEmpty() ? QByteArray("") : QByteArray::fromHex(text.toLatin1());
            } else value = text;
        }
        if (mode == "v" && !value.isValid()) {
            bound << prefix + "NULL" + cast;
            preview << prefix + "NULL" + cast;
            continue;
        }
        result.values << value;
        const auto marker=jdbc ? QString("?") : "$" + QString::number(result.values.size());
        // pgJDBC can bind text as VARCHAR; force the registered PostgreSQL
        // input function for arrays, enums and other types that need it.
        bound << prefix + (generic && value.userType()!=QMetaType::QByteArray ? "("+marker+"::text)" : marker) + cast;
        preview << prefix + valueSql(value,driver) + cast;
    }
    const auto command = (procedure ? QString("CALL ") :
        (driver==DatabaseKind::UxDb || driver==DatabaseKind::HighGo) && isPackageMember(node) ? QString("SELECT ") : QString("SELECT * FROM ")) + target + '(';
    result.boundSql = command + bound.join(", ") + ")";
    result.preview = command + preview.join(", ") + ");";
    return result;
}
}

void readPostgresRoutineCall(Database& db, const ConnectionProfile& profile, SourceDefinition& definition,
                             const Cancellation& cancel,bool genericJdbc) {
    const bool openGauss=usesGaussCatalog(profile.driver);
    const bool kingbase=profile.driver==DatabaseKind::Kingbase;
    const bool openTenBase=profile.driver==DatabaseKind::OpenTenBase;
    const bool jdbc=genericJdbc || usesPostgresJdbcBindings(profile.driver);
    if (!usesTypedPgwireValues(profile.driver) && !jdbc) return;
    const PostgresCatalogNames names(profile.driver);
    auto& node = definition.node;
    const auto id = oidText(node.key);
    const auto readBound=[&](QString sql,int maxRows=2) {
        if (jdbc) sql.replace("$1",genericJdbc ? "?::text" : "?");
        return read(db,names.qualifyCatalogSql(sql),cancel,{id},maxRows);
    };
    const auto package=isPackageMember(node);
    const auto memberPredicate = openTenBase ?
        QString(package ? " AND k.oid IS NOT NULL AND p.oid=ANY(k.pkgfunc)" : " AND k.oid IS NULL") : kingbase ?
        QString(package ? " AND EXISTS" : " AND NOT EXISTS")+
            "(SELECT 1 FROM sys_catalog.sys_package k WHERE k.pkgnamespace=p.pronamespace AND (p.oid=ANY(k.pkgspecfuncs)"+
            QString(package ? "" : " OR p.oid=ANY(k.pkgbodyfuncs)") + "))"
        : openGauss ? QString(package ? " AND p.propackageid<>0 AND NOT p.proisprivate" : " AND p.propackageid=0") : QString{};
    const auto schemaName=openTenBase ? "COALESCE(owner.nspname,n.nspname)" : "n.nspname";
    const auto identity = readBound("SELECT pg_catalog.current_database(),"+QString(schemaName)+",p.proname,"+postgresRoutineKindSql(profile.driver)+","
        "l.lanname,p.pronargdefaults,EXISTS(SELECT 1 FROM pg_catalog.pg_proc q WHERE q.pronamespace=p.pronamespace "
        "AND q.proname=p.proname AND q.oid<>p.oid" +
        QString(openGauss ? " AND q.propackageid=p.propackageid AND NOT q.proisprivate" : "") +
        "),p.prosrc FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace "
        "JOIN pg_catalog.pg_language l ON l.oid=p.prolang " +
        QString(openTenBase ?
            "LEFT JOIN pg_catalog.pg_package k ON k.pkgcrrspndingns=p.pronamespace "
            "LEFT JOIN pg_catalog.pg_namespace owner ON owner.oid=k.pkgnamespace " : "") +
        "WHERE p.oid=CAST($1 AS oid)" +
        memberPredicate);
    const auto row = identity.rows.value(0);
    const QString kind = node.kind == "procedure" ? "p" : "f";
    const auto database = targetsDatabase(profile,node);
    const auto reported=row.value(0).toString();
    const bool matchesDatabase=database.isEmpty() || reported==database ||
        (profile.driver==DatabaseKind::Doltgres && reported==database.section('/',0,0));
    const auto reportedKind = row.value(3).toString();
    const bool matchesKind = reportedKind == kind || (profile.driver == DatabaseKind::HighGo &&
        kind == "f" && reportedKind == "w");
    if (identity.rows.size() != 1 || !matchesDatabase ||
        row.value(1).toString() != node.schema || row.value(2).toString() != node.object || !matchesKind)
        fail("例程或参数签名已变化，请刷新目录。");
    if (node.database.isEmpty()) node.database = row.value(0).toString();
    const bool overloaded = QStringList{"t","true","1"}.contains(row.value(6).toString());
    definition.creationContext["pgCallOverloaded"] = overloaded;
    if (profile.driver == DatabaseKind::IvorySql) definition.creationContext["ivoryCallIdentifiers"] = true;
    if (usesGaussJdbc(profile.driver)) definition.creationContext["openGaussCall"]=true;
    if (usesRenamedPostgresCatalog(profile.driver) || openTenBase || profile.driver==DatabaseKind::HighGo)
        definition.creationContext["pgCallDriver"]=int(profile.driver);
    definition.creationContext["pgRoutineLanguage"] = row.value(4).toString();
    if (genericJdbc) definition.creationContext["pgGenericJdbc"]=true;
    definition.debugSql = row.value(7).toString();
    const QString position=openGauss ? "p.i" : "a.ordinality::integer";
    const QString argumentSource=openGauss
        ? "FROM (SELECT p.*,pg_catalog.generate_series(1,COALESCE(pg_catalog.array_length(p.proallargtypes,1),p.pronargs)) i "
          "FROM pg_catalog.pg_proc p WHERE p.oid=CAST($1 AS oid)) p "
          "JOIN pg_catalog.pg_type t ON t.oid=CASE WHEN p.proallargtypes IS NULL THEN p.proargtypes[p.i-1] "
          "ELSE p.proallargtypes[p.i] END "
        : "FROM pg_catalog.pg_proc p CROSS JOIN LATERAL "
          "pg_catalog.unnest(COALESCE(p.proallargtypes,p.proargtypes::oid[])) WITH ORDINALITY a(typ,ordinality) "
          "JOIN pg_catalog.pg_type t ON t.oid=a.typ ";
    const auto parameters = readBound("SELECT "+position+",COALESCE(p.proargnames["+position+"],''),"
        "COALESCE(p.proargmodes["+position+"],'i'),pg_catalog.format_type(t.oid,NULL),"
        "CASE WHEN et.typarray=t.oid THEN en.nspname ELSE n.nspname END,"
        "CASE WHEN et.typarray=t.oid THEN et.typname ELSE t.typname END,"
        "COALESCE(et.typarray=t.oid,false),t.typtype,p.pronargs "+argumentSource+
        "JOIN pg_catalog.pg_namespace n ON n.oid=t.typnamespace "
        "LEFT JOIN pg_catalog.pg_type et ON et.oid=t.typelem "
        "LEFT JOIN pg_catalog.pg_namespace en ON en.oid=et.typnamespace "+
        (openGauss ? QString{} : QString("WHERE p.oid=CAST($1 AS oid) "))+"ORDER BY "+position,256);
    int seenInputs = 0;
    definition.parameters.clear();
    const auto defaults = row.value(5).toInt();
    for (const auto& field : parameters.rows) {
        const auto mode = field.value(2).toString();
        if (mode != "t" && mode != "o") ++seenInputs;
        const bool hasDefault = !overloaded && mode == "i" && seenInputs > field.value(8).toInt() - defaults;
        auto parameter = node;
        parameter.kind = "parameter";
        parameter.expandable = false;
        parameter.name = field.value(1).toString();
        if (parameter.name.isEmpty()) parameter.name = "$" + field.value(0).toString();
        const auto label = mode == "t" || mode == "o" ? "OUT " : mode == "b" ? "INOUT " : "IN ";
        parameter.detail = label + field.value(3).toString();
        const auto isArray = QStringList{"t","true","1"}.contains(field.value(6).toString());
        parameter.tableProperties = {{"pgArgMode",mode},{"pgArgTypeSchema",field.value(4)},
            {"pgArgTypeName",field.value(5)},{"pgArgArray",isArray},{"pgPseudoType",field.value(7).toString()=="p"},
            {"defaulted",hasDefault}};
        definition.parameters << std::move(parameter);
    }
}

QString postgresRoutineCallSql(const SourceDefinition& definition, const QHash<int,JdbcRoutineArgument>& args) {
    return plan(definition,args).preview;
}

QueryResult executePostgresRoutine(const ConnectionProfile& profile, const SourceDefinition& definition,
                                   const QHash<int,JdbcRoutineArgument>& args, const Cancellation& cancel, bool trace) {
    const bool generic=isGenericJdbc(profile.driver) && genericJdbcPostgresObject(definition.node);
    if ((!generic && !usesTypedPgwireValues(profile.driver) && !usesPostgresJdbcBindings(profile.driver)) ||
        profile.readOnly || profile.http.enabled)
        fail("调用需要可写的 PostgreSQL 直连或 SSH 连接。");
    const auto call = plan(definition,args);
    auto target = scopeDatabase(profile,definition.node);
    target.advanced.initialSql.clear();
    const auto db = connectDatabase(target);
    if (generic) requireGenericJdbcPostgresScope(*db,definition.node,cancel,true);
    const auto current = readSourceDefinition(*db,target,definition.node,cancel);
    if (current.sql != definition.sql || current.creationContext != definition.creationContext ||
        current.parameters.size() != definition.parameters.size() ||
        !std::equal(current.parameters.cbegin(),current.parameters.cend(),definition.parameters.cbegin(),
            [](const auto& a, const auto& b) { return a.name == b.name && a.detail == b.detail &&
                a.tableProperties == b.tableProperties; }))
        fail("定义或参数已变化，请重新读取后调用。");
    if (generic) {
        // Deparse in pg_catalog, then use the original default path for the
        // routine's own SQL unless the routine sets a path explicitly.
        read(*db,"RESET search_path",cancel);
        const QueryLimits limits{5000,15*1024*1024,1024*1024};
        if (!trace) return db->executeBound(call.boundSql,call.values,limits,cancel);
        read(*db,"SET client_min_messages = NOTICE",cancel);
        return db->executeJdbcWithWarnings(call.boundSql,call.values,limits,cancel);
    }
    if (trace && profile.driver!=DatabaseKind::CockroachDb) fail("此引擎不支持 CockroachDB 会话跟踪。");
    if (trace) read(*db,"SET tracing = on",cancel);
    auto result=db->executeBound(call.boundSql,call.values,{5000,15*1024*1024,1024*1024},cancel);
    if (trace && !result.cancelled && !cancel->load()) {
        auto ended=db->execute("SET tracing = off",{},cancel);
        if (ended.error.isEmpty() && !ended.cancelled) {
            auto traceRows=db->execute("SHOW TRACE FOR SESSION",{2000,4*1024*1024,8192},cancel);
            if (!traceRows.error.isEmpty()) ended.error=traceRows.error;
            else if (!traceRows.cancelled) result.moreResults << std::move(traceRows);
        }
        if (!ended.error.isEmpty()) {
            QueryResult diagnostic;
            diagnostic.columns= QStringList{"会话跟踪"};
            diagnostic.rows={{ended.error}};
            result.moreResults << std::move(diagnostic);
        }
    }
    return result;
}

QString postgresRoutineValidationPreview(const ConnectionProfile& profile, const CatalogNode& node) {
    if ((!usesPostgresCatalogDdl(profile.driver) && profile.driver!=DatabaseKind::YugabyteDb &&
         !usesPostgresJdbcBindings(profile.driver) && profile.driver!=DatabaseKind::Doltgres) || profile.readOnly || profile.http.enabled ||
        isSystemCatalogNode(profile.driver,node) || node.schema.isEmpty() || node.object.isEmpty())
        fail("请选择可写的 PostgreSQL 用户例程。");
    if (profile.driver==DatabaseKind::Doltgres)
        return "-- 在 DoltgreSQL 分支的事务中验证保存定义并回滚 " + quoted(node.schema,node.object);
    if (node.kind == "trigger") return "-- 验证触发器绑定的 PostgreSQL 触发函数 " + quoted(node.schema,node.object);
    return "-- 验证 PostgreSQL 例程定义 " + quoted(node.schema,node.object) + "，OID " + oidText(node.key);
}

void validatePostgresRoutine(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                             const Cancellation& cancel) {
    postgresRoutineValidationPreview(profile,node);
    const auto database = targetsDatabase(profile,node);
    const auto lookup=[&](QString sql,const QVector<QVariant>& args) {
        if (usesPostgresJdbcBindings(profile.driver)) sql.replace(QRegularExpression("\\$[1-4]"),"?");
        return read(db,PostgresCatalogNames(profile.driver).qualifyCatalogSql(sql),cancel,args);
    };
    if (profile.driver==DatabaseKind::Doltgres) {
        prepareDoltgresWrite(db,database,cancel);
        read(db,"BEGIN",cancel);
        try {
            const auto result=node.kind=="trigger"
                ? lookup("SELECT ns.nspname,p.proname,l.lanname,pg_catalog.pg_get_functiondef(p.oid),p.prokind "
                         "FROM pg_catalog.pg_trigger t JOIN pg_catalog.pg_class c ON c.oid=t.tgrelid "
                         "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                         "JOIN pg_catalog.pg_proc p ON p.oid=t.tgfoid "
                         "JOIN pg_catalog.pg_namespace ns ON ns.oid=p.pronamespace "
                         "JOIN pg_catalog.pg_language l ON l.oid=p.prolang "
                         "WHERE n.nspname=$1 AND c.relname=$2 AND t.tgname=$3 AND NOT t.tgisinternal",
                         {node.schema,node.key,node.object})
                : lookup("SELECT n.nspname,p.proname,l.lanname,pg_catalog.pg_get_functiondef(p.oid),p.prokind "
                         "FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace "
                         "JOIN pg_catalog.pg_language l ON l.oid=p.prolang "
                         "WHERE p.oid=$1::oid AND n.nspname=$2 AND p.proname=$3 AND p.prokind::text=$4",
                         {oidText(node.key),node.schema,node.object,node.kind=="procedure"?"p":"f"});
            const auto row=result.rows.value(0);
            const auto language=row.value(2).toString();
            if (result.rows.size()!=1 || (language!="plpgsql" && language!="sql"))
                fail("只能验证可唯一识别的 SQL 或 PL/pgSQL 例程。");
            auto target=node;
            target.kind=row.value(4).toString()=="p" ? "procedure" : "function";
            target.schema=row.value(0).toString();
            target.object=row.value(1).toString();
            if (isSystemCatalogNode(profile.driver,target)) fail("系统例程仅供查看。");
            auto definition=rewriteSourceTarget(row.value(3).toString().trimmed(),profile,target);
            const QRegularExpression header(R"(\ACREATE\s+(?:OR\s+REPLACE\s+)?(FUNCTION|PROCEDURE)\b)",
                                            QRegularExpression::CaseInsensitiveOption);
            const auto match=header.match(definition);
            if (!match.hasMatch() || match.captured(1).compare(target.kind,Qt::CaseInsensitive)!=0)
                fail("例程定义不完整。");
            definition.replace(0,match.capturedLength(),"CREATE OR REPLACE "+target.kind.toUpper());
            std::string error;
            if (!sql::isSingleStatement(definition.toStdString(),scriptDialect(profile.driver),error))
                fail(QString::fromStdString(error));
            read(db,definition,cancel);
            read(db,"ROLLBACK",cancellation());
        } catch (...) {
            try { read(db,"ROLLBACK",cancellation()); } catch (...) {}
            throw;
        }
        return;
    }
    if (profile.driver==DatabaseKind::Kingbase) {
        const bool trigger=node.kind=="trigger";
        if (trigger && node.key.isEmpty()) fail("请选择带宿主表的触发器。");
        const auto exact = trigger ?
            lookup("SELECT pg_catalog.current_database(),c.relname,t.oid::text FROM pg_catalog.pg_trigger t "
                   "JOIN pg_catalog.pg_class c ON c.oid=t.tgrelid JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                   "WHERE n.nspname=$1 AND t.tgname=$2 AND NOT t.tgisinternal",{node.schema,node.object}) :
            lookup("SELECT pg_catalog.current_database(),pg_catalog.pg_get_function_identity_arguments(p.oid),p.oid::text "
                   "FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace "
                   "WHERE p.oid=CAST($1 AS oid) AND n.nspname=$2 AND p.proname=$3 AND p.prokind::text=$4",
                   {oidText(node.key),node.schema,node.object,node.kind=="procedure"?"p":"f"});
        const auto row=exact.rows.value(0);
        if (exact.rows.size()!=1 || (!database.isEmpty() && database!=row.value(0).toString()) ||
            !row.value(2).toUInt() || (trigger && row.value(1).toString()!=node.key))
            fail("无法唯一确认待编译对象。请刷新目录。");
        const auto command = "ALTER "+node.kind.toUpper()+' '+quoted(node.schema,node.object,profile.driver)+
            (trigger ? QString{} : '('+row.value(1).toString()+')')+" COMPILE";
        read(db,command,cancel);
        return;
    }
    QueryResult result;
    if (node.kind == "trigger") {
        if (node.key.isEmpty()) fail("请重新选择有宿主表的触发器。");
        result = lookup("SELECT pg_catalog.current_database(),p.oid::text,l.lanname,v.proname,vn.nspname "
            "FROM pg_catalog.pg_trigger t JOIN pg_catalog.pg_class c ON c.oid=t.tgrelid "
            "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace JOIN pg_catalog.pg_proc p ON p.oid=t.tgfoid "
            "JOIN pg_catalog.pg_language l ON l.oid=p.prolang LEFT JOIN pg_catalog.pg_proc v ON v.oid=l.lanvalidator "
            "LEFT JOIN pg_catalog.pg_namespace vn ON vn.oid=v.pronamespace "
            "WHERE n.nspname=$1 AND c.relname=$2 AND t.tgname=$3 AND NOT t.tgisinternal",
            {node.schema,node.key,node.object});
    } else {
        result = lookup("SELECT pg_catalog.current_database(),p.oid::text,l.lanname,v.proname,vn.nspname "
            "FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace "
            "JOIN pg_catalog.pg_language l ON l.oid=p.prolang LEFT JOIN pg_catalog.pg_proc v ON v.oid=l.lanvalidator "
            "LEFT JOIN pg_catalog.pg_namespace vn ON vn.oid=v.pronamespace "
            "WHERE p.oid=$1::oid AND n.nspname=$2 AND p.proname=$3 AND ("+
            postgresRoutineKindSql(profile.driver)+")::text=$4",
            {oidText(node.key),node.schema,node.object,node.kind=="procedure"?"p":"f"});
    }
    const auto row = result.rows.value(0);
    const auto language = row.value(2).toString().toLower();
    const auto validator = row.value(3).toString().toLower();
    if (result.rows.size()!=1 || (!database.isEmpty() && row.value(0).toString()!=database))
        fail("无法确认需要编译或验证的例程。请刷新目录。");
    const PostgresCatalogNames names(profile.driver);
    const bool builtin=row.value(4).toString().compare(names.schema,Qt::CaseInsensitive)==0 &&
        ((language=="plpgsql" && validator=="plpgsql_validator") ||
         (language=="sql" && validator=="fmgr_sql_validator") ||
         (profile.driver==DatabaseKind::UxDb && ((language=="pluxsql" && validator=="pluxsql_validator") ||
                                                (language=="plsql" && validator=="plsql_validator"))) ||
         (profile.driver==DatabaseKind::IvorySql && language=="plisql" && validator=="plisql_validator"));
    if (!builtin && profile.driver==DatabaseKind::PolarDbPostgres &&
        QStringList{"plsql","spl","edbspl"}.contains(language)) {
        requirePolarPackageVersion(db,cancel,"2.0.14.22.48.0","独立编译 Oracle 兼容例程");
        const auto count=node.kind=="trigger"
            ? read(db,"SELECT count(*) FROM pg_catalog.pg_trigger t JOIN pg_catalog.pg_class c ON c.oid=t.tgrelid "
                "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=$1 "
                "AND t.tgname=$2 AND NOT t.tgisinternal",cancel,{node.schema,node.object})
            : read(db,"SELECT count(*) FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace "
                "WHERE n.nspname=$1 AND p.proname=$2 AND p.prokind::text=$3",
                cancel,{node.schema,node.object,node.kind=="procedure"?"p":"f"});
        if (count.rows.value(0).value(0).toInt()!=1)
            fail("独立编译需要名称在此 Schema 内唯一。请通过保存所选定义重新编译。");
        read(db,"ALTER "+node.kind.toUpper()+' '+quoted(node.schema,node.object)+" COMPILE",cancel);
        return;
    }
    if ((profile.driver==DatabaseKind::OpenGauss || profile.driver==DatabaseKind::GaussDb) &&
        node.kind!="trigger" && language=="plpgsql") {
        const auto options=read(db,"SHOW behavior_compat_options",cancel);
        auto flags=options.rows.value(0).value(0).toString().split(',');
        for (auto& flag:flags) flag=flag.trimmed();
        if (flags.contains("plpgsql_dependency")) {
            const auto signature=lookup("SELECT pg_catalog.pg_get_function_identity_arguments($1::oid)",
                {oidText(row.value(1).toString())});
            if (signature.rows.size()!=1) fail("无法核对 openGauss 例程参数。");
            read(db,"ALTER "+node.kind.toUpper()+' '+quoted(node.schema,node.object)+
                "("+signature.rows.front().value(0).toString()+") COMPILE",cancel);
            return;
        }
    }
    if (!builtin)
        fail("未找到受支持的原生例程验证器。请确认所选对象、权限及语言。");
    read(db,"SET check_function_bodies = on",cancel);
    lookup("SELECT " + names.builtin(profile.driver==DatabaseKind::UxDb ? quoteIdentifier(row.value(3).toString(),profile.driver) : validator) + "($1::oid)",
           {oidText(row.value(1).toString())});
}
}
