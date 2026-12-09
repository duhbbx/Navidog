#include "quesail/jdbc_routine_call.hpp"
#include "jdbc_catalog.hpp"
#include "quesail/package_members.hpp"
#include "quesail/query_context.hpp"
#include "quesail/sql.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/debugger.hpp"
#include "quesail/redshift_routines.hpp"
#include "quesail/vendor_routines.hpp"

#include <QElapsedTimer>

#include <QRegularExpression>
#include <QScopeGuard>
#include <algorithm>

namespace quesail {
namespace {
constexpr auto driver = DatabaseKind::Dameng;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

struct ArgumentType {
    QString type;
    bool input = false, output = false, returned = false;
};
ArgumentType argumentType(const CatalogNode& parameter) {
    static const QRegularExpression spec(R"(^(IN OUT|OUT IN|IN/OUT|INOUT|OUT|IN|RETURN)\s+(.+)$)",
                                         QRegularExpression::CaseInsensitiveOption);
    const auto match = spec.match(parameter.detail.simplified());
    if (!match.hasMatch()) fail("无法识别例程参数类型：" + parameter.name);
    const auto mode = match.captured(1).toUpper();
    const bool returned = parameter.name == "RETURN" && (mode == "OUT" || mode == "RETURN");
    return {match.captured(2), mode != "OUT" && mode != "RETURN", mode != "IN", returned};
}

int jdbcType(const QString& text) {
    static const QHash<QString,int> codes{
        {"BIT",-7},{"BOOLEAN",16},{"TINYINT",-6},{"BYTEINT",-6},{"NATIVE_SMALLINT",5},{"NATIVE_INTEGER",4},{"NATIVE_BIGINT",-5},{"NATIVE_REAL",7},{"NATIVE_DOUBLE",8},{"SMALLINT",5},{"INT",4},{"INTEGER",4},
        {"BIGINT",-5},{"PLS_INTEGER",4},{"BINARY_INTEGER",4},{"NUMBER",3},{"NUMERIC",3},{"DECIMAL",3},{"DEC",3},
        {"REAL",7},{"FLOAT",6},{"DOUBLE",8},{"DOUBLE PRECISION",8},{"BINARY_FLOAT",7},{"BINARY_DOUBLE",8},{"DECFLOAT",3},
        {"CHAR",1},{"CHARACTER",1},{"NCHAR",-15},{"VARCHAR",12},{"VARCHAR2",12},{"NVARCHAR",-9},{"NVARCHAR2",-9},
        {"DATE",91},{"TIME",92},{"TIMESTAMP",93},{"DATETIME",93},
        {"TIME WITH TIME ZONE",2013},{"TIMESTAMP WITH TIME ZONE",2014},{"DATETIME WITH TIME ZONE",2014},
        {"TIMESTAMP WITH LOCAL TIME ZONE",93},{"DATETIME WITH LOCAL TIME ZONE",93},
        {"BINARY",-2},{"VARBINARY",-3},{"RAW",-3},{"BLOB",2004},{"IMAGE",2004},
        {"CLOB",2005},{"TEXT",2005},{"NCLOB",2011},{"CURSOR",2012},{"SYS_REFCURSOR",2012},{"REF CURSOR",2012}
    };
    static const QRegularExpression precision(R"(\([^()]*\))");
    auto key = QString(text).toUpper().remove(precision).simplified();
    if (key.startsWith("INTERVAL ")) return 12; // DM JDBC accepts string values for interval types.
    const auto type = codes.value(key,0);
    if (!type) fail("JDBC 调用暂不支持参数类型 " + text + "，请在 SQL 编辑器中使用原生类型。");
    return type;
}

QVariant valueFor(const QString& text, int type) {
    if (text.toUtf8().size() > 1024 * 1024)
        fail("单个调用参数不能超过 1 MiB。");
    if (type == -2 || type == -3 || type == 2004) {
        const auto value = text.trimmed().toLatin1();
        static const QRegularExpression hex(R"(^(?:[0-9a-fA-F]{2})*$)");
        if (!hex.match(QString::fromLatin1(value)).hasMatch()) fail("二进制参数需要偶数位十六进制字符。");
        return QByteArray::fromHex(value);
    }
    if (type == 2012) fail("游标仅能作为 JDBC 输出参数。");
    if (type == -7 || type == 16) {
        const auto value = text.trimmed().toLower();
        if (value == "1" || value == "true") return QString("true");
        if (value == "0" || value == "false") return QString("false");
        fail("布尔参数需要 true、false、1 或 0。");
    }
    if (type == 3) {
        static const QRegularExpression decimal(R"(^[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?$)");
        if (!decimal.match(text.trimmed()).hasMatch()) fail("请输入有效的十进制数。");
        return text.trimmed();
    }
    // Preserve an empty text value as distinct from an explicit NULL.
    return text.isNull() ? QStringLiteral("") : text;
}

QString identifier(const QString& name, DatabaseKind kind = driver) {
    const int length = kind == DatabaseKind::YashanDb || supportsNativeMySqlRoutineCall(kind) ? 64 : 128;
    const auto size = supportsNativeMySqlRoutineCall(kind) ? name.size() : name.toUtf8().size();
    if (name.trimmed().isEmpty() || size > length || name.contains(QChar::Null) ||
        name.contains('\n') || name.contains('\r'))
        fail("例程或参数名称无效。");
    return quoteIdentifier(name, kind);
}

struct MySqlCall {
    QVector<QVariant> values;
    QStringList setup;
    QString invoke, readOutputs;
};

MySqlCall mysqlCall(DatabaseKind kind,const SourceDefinition& definition, const QHash<int,JdbcRoutineArgument>& arguments) {
    if (!supportsNativeMySqlRoutineCall(kind)) fail("此数据库不支持原生例程调用。");
    const bool maria = kind == DatabaseKind::MariaDB;
    const auto& node = definition.node;
    const bool function = node.kind == "function";
    if (!definition.exists || (!function && node.kind != "procedure") ||
        isSystemCatalogNode(kind,node) || definition.parameters.size() > 256)
        fail("请选择已读取完整签名的用户函数或存储过程。");
    const auto identifierKind = kind == DatabaseKind::GoldenDb && isPackageMember(node) ? DatabaseKind::Oracle : kind;
    auto target = identifier(node.database,identifierKind) + ".";
    if (isPackageMember(node)) {
        if (!maria && kind != DatabaseKind::GoldenDb) fail("此连接不支持包成员调用。");
        if (kind == DatabaseKind::GoldenDb && definition.creationContext.value("goldenDbMemberOverloaded").toBool())
            fail("此包成员存在重载。请用原生 SQL 及明确的类型调用。");
        target += identifier(node.tableProperties.value("packageName").toString(),identifierKind) + ".";
    }
    target += identifier(node.object,identifierKind);
    MySqlCall call;
    QStringList variables, outputs;
    bool hasReturn = false, omittedDefault = false;
    qint64 bytes = 0;
    for (int i = 0; i < definition.parameters.size(); ++i) {
        const auto& parameter = definition.parameters[i];
        const auto mode = argumentType(parameter);
        if (parameter.detail.startsWith("RETURN ",Qt::CaseInsensitive)) {
            if (!function || hasReturn) fail("函数返回参数有歧义。");
            hasReturn = true;
            continue;
        }
        if (function && mode.output && !maria) fail("此方言的函数调用仅支持输入参数。");
        const auto input = arguments.value(i);
        if (input.mode == JdbcRoutineArgumentMode::Default) {
            if ((!maria && kind != DatabaseKind::GoldenDb) || mode.output || !parameter.tableProperties.value("defaulted").toBool())
                fail("此参数没有可用的默认值。");
            omittedDefault = true;
            continue;
        }
        if (omittedDefault) fail("只可省略末尾连续的默认参数。");
        const auto variable = "@quesail_arg_" + QString::number(i + 1);
        variables << variable;
        call.setup << "SET " + variable + " = ?";
        QVariant value;
        if (mode.input && input.mode == JdbcRoutineArgumentMode::Value) {
            const auto type = mode.type.toUpper().section('(',0,0).section(' ',0,0);
            if (type == "GEOMETRY" || type == "POINT" || type == "LINESTRING" || type == "POLYGON" ||
                type.startsWith("MULTI") || type == "GEOMETRYCOLLECTION")
                fail("空间参数请在 SQL 编辑器中使用空间构造函数。");
            const bool binary = type == "BINARY" || type == "VARBINARY" || type.endsWith("BLOB");
            const bool numeric = type == "DECIMAL" || type == "NUMERIC" || type == "DEC" || type == "NUMBER" ||
                type == "FLOAT" || type == "DOUBLE" || type == "REAL" || type.endsWith("INT") ||
                type == "INTEGER" || type == "BIT" || type == "YEAR";
            value = valueFor(input.text, binary ? -3 : numeric ? 3 : 12);
            bytes += input.text.toUtf8().size();
            if (bytes > 4 * 1024 * 1024) fail("调用参数总计不能超过 4 MiB。");
        }
        call.values << value;
        if (mode.output) outputs << variable + " AS " + identifier(parameter.name,kind);
    }
    if (function != hasReturn) fail("函数缺少返回类型，请重新读取签名。");
    const auto invocation = target + "(" + variables.join(", ") + ")";
    if (function && !outputs.isEmpty()) {
        call.invoke = "SET @quesail_return = " + invocation;
        outputs.prepend("@quesail_return AS `result`");
    } else {
        call.invoke = function ? "SELECT " + invocation + " AS `result`" : "CALL " + invocation;
    }
    if (!outputs.isEmpty()) call.readOutputs = "SELECT " + outputs.join(", ");
    return call;
}
}

bool jdbcRoutineInput(const CatalogNode& parameter) {
    try { return argumentType(parameter).input; }
    catch (const std::exception&) { return false; }
}

QString jdbcDebugCallSql(DatabaseKind kind, const SourceDefinition& definition, const QHash<int,QString>& inputs) {
    const bool yashan = kind == DatabaseKind::YashanDb || kind==DatabaseKind::Oscar;
    const auto& node = definition.node;
    const auto target = identifier(node.schema, kind) + "." + identifier(node.object, kind);
    QStringList arguments, declarations;
    bool omitted = false;
    static const QRegularExpression scalarType(R"(\A[A-Z][A-Z0-9_ () ,]*\z)");
    for (int i = 0; i < definition.parameters.size(); ++i) {
        const auto& parameter = definition.parameters[i];
        const auto mode = argumentType(parameter);
        if (mode.returned) {
            if (!yashan) continue;
            auto type = mode.type.toUpper();
            jdbcType(type);
            if (!scalarType.match(type).hasMatch()) fail("无法生成函数返回变量声明。");
            if (QStringList{"CHAR","VARCHAR","VARCHAR2","NCHAR","NVARCHAR","NVARCHAR2","RAW"}.contains(type)) type += "(32767)";
            declarations << "    quesail_debug_return " + type + ";";
            continue;
        }
        auto expression = inputs.value(i,"NULL").trimmed();
        if (expression.compare("DEFAULT",Qt::CaseInsensitive)==0) {
            if (mode.output || !parameter.tableProperties.value("defaulted").toBool())
                fail("此参数没有可用默认值：" + parameter.name);
            omitted = true;
            continue;
        }
        if (expression.isEmpty()) expression = "NULL";
        const auto bytes = expression.toUtf8();
        const std::string_view source(bytes.constData(), bytes.size());
        const auto lexed = sql::lex(source,sql::Dialect::Oracle);
        if (bytes.size() > 16384 || !lexed.diagnostics.empty() ||
            std::any_of(lexed.tokens.cbegin(),lexed.tokens.cend(),[&](const auto& token) {
                return token.kind == sql::TokenKind::Comment ||
                    (token.kind == sql::TokenKind::Symbol && bytes.mid(token.begin,token.end-token.begin) == ";");
            }))
            fail("请填写单个参数值或表达式。");
        if (mode.output) {
            auto type = mode.type.toUpper();
            jdbcType(type);
            if (!scalarType.match(type).hasMatch()) fail("请手动声明此输出参数的类型。");
            if (yashan && QStringList{"CHAR","VARCHAR","VARCHAR2","NCHAR","NVARCHAR","NVARCHAR2","RAW"}.contains(type)) type += "(32767)";
            if (yashan && QStringList{"CURSOR","REF CURSOR"}.contains(type)) type = "SYS_REFCURSOR";
            const auto name = "quesail_debug_arg_" + QString::number(i+1);
            declarations << "    " + name + " " + type + (mode.input ? " := " + expression : QString{}) + ";";
            expression = name;
        }
        arguments << (omitted ? identifier(parameter.name, kind) + " => " + expression : expression);
    }
    const QString prefix = !yashan ? QString("CALL ") :
        node.kind == "function" ? QString("quesail_debug_return := ") : QString{};
    const auto call = prefix + target + "(" + arguments.join(", ") + ");";
    if (declarations.isEmpty()) return yashan ? "BEGIN\n    " + call + "\nEND;" : call;
    return "DECLARE\n" + declarations.join('\n') + "\nBEGIN\n    " + call + "\nEND;\n/";
}

JdbcRoutineCall jdbcRoutineCall(DatabaseKind kind, const SourceDefinition& definition,
                                const QHash<int,JdbcRoutineArgument>& values) {
    if (kind==DatabaseKind::Trino) {
        const auto& node=definition.node;
        if (!definition.exists || node.kind!="function" || node.key.isEmpty() || definition.parameters.size()>256)
            fail("请选择具有完整签名的函数重载。");
        JdbcRoutineCall result;
        QStringList arguments;
        for (int i=0;i<definition.parameters.size();++i) {
            const auto& parameter=definition.parameters[i];
            const auto mode=argumentType(parameter);
            const auto value=values.value(i);
            if (mode.returned) continue;
            if (!mode.input || mode.output || !trinoScalarType(mode.type) ||
                value.mode==JdbcRoutineArgumentMode::Default)
                fail("请在 SQL 编辑器中用原生类型填写所有参数。");
            const bool binary=mode.type.compare("varbinary",Qt::CaseInsensitive)==0;
            const auto jdbc=binary ? -3 : 12;
            result.parameters << JdbcCallParameter{parameter.name,mode.type,jdbc,true,false,
                value.mode==JdbcRoutineArgumentMode::Value ? valueFor(value.text,jdbc) : QVariant{}};
            arguments << "CAST(? AS "+mode.type+")";
        }
        result.sql="SELECT "+identifier(node.database,kind)+"."+identifier(node.schema,kind)+"."+
            identifier(node.object,kind)+"("+arguments.join(", ")+") AS RESULT";
        return result;
    }
    const auto db2 = kind == DatabaseKind::Db2;
    const bool derby=kind==DatabaseKind::Derby;
    const auto teradata = kind == DatabaseKind::Teradata;
    const bool redshift=kind==DatabaseKind::Redshift;
    const bool xugu=kind==DatabaseKind::XuguDb;
    const bool jdbcPsm=xugu || kind==DatabaseKind::SunDb || kind==DatabaseKind::Oscar;
    if (!usesSchemaOnlyJdbc(kind) && !db2 && !teradata && !redshift && !jdbcPsm && !derby) fail("此数据库不支持此 JDBC 调用方式。");
    const auto& node = definition.node;
    if (!definition.exists || (node.kind != "function" && node.kind != "procedure"))
        fail("请选择已保存的函数或存储过程。");
    if (teradata && (node.kind!="procedure" || isSystemCatalogNode(kind,node))) fail("请选择 Teradata 用户存储过程。");
    if (definition.parameters.size() > 256) fail("例程参数数量超过上限。");
    if (db2 && (node.key.isEmpty() || definition.creationContext.value("db2MemberUnimplemented").toBool()))
        fail("请选择保有精确 SPECIFIC NAME 且已实现的 Db2 例程。");
    if (db2 && isSystemCatalogNode(kind,node)) fail("请选择 Db2 用户例程。");
    auto name = identifier(teradata?node.database:node.schema, kind) + ".";
    if (isPackageMember(node)) name += identifier(node.tableProperties.value("packageName").toString(), kind) + ".";
    name += identifier(node.object, kind);
    JdbcRoutineCall result;
    QStringList placeholders;
    bool hasReturn = false, skipped = false;
    const bool db2Function = db2 && node.kind == "function";
    const bool derbyFunction=derby && node.kind=="function";
    if (derby && (node.key.isEmpty() || isSystemCatalogNode(kind,node))) fail("请选择身份已确认的 Derby 用户例程。");
    const auto db2FunctionType = definition.creationContext.value("db2FunctionType").toString();
    if (db2Function && !QStringList{"","S","T","R","C"}.contains(db2FunctionType))
        fail("此 Db2 函数类型需要在查询编辑器中手动调用。");
    for (int i = 0; i < definition.parameters.size(); ++i) {
        const auto& parameter = definition.parameters[i];
        const auto mode = argumentType(parameter);
        const auto input = values.value(i);
        if ((db2Function || derbyFunction) && parameter.detail.startsWith("RETURN ")) continue;
        if (redshift && (mode.returned || !mode.input)) continue;
        if (mode.returned) {
            if (node.kind != "function" || hasReturn) fail("函数返回参数有歧义。");
            result.parameters.prepend({"RETURN", mode.type, jdbcType(mode.type), false, true, {}});
            hasReturn = true;
            continue;
        }
        if (mode.input && input.mode == JdbcRoutineArgumentMode::Default) {
            if (db2 || teradata || redshift || derby) fail("请为所选例程提供全部输入参数。");
            if (mode.output || !parameter.tableProperties.value("defaulted").toBool())
                fail("此参数没有可用默认值：" + parameter.name);
            skipped = true;
            continue;
        }
        if (db2 && !parameter.tableProperties.value("db2ParameterBuiltin",true).toBool())
            fail("Db2 用户定义类型参数请在查询编辑器中显式转换后调用。");
        auto typeName=mode.type;
        if (teradata) {
            static const QRegularExpression attributes(R"(\s+(?:CHARACTER SET|CASESPECIFIC|NOT CASESPECIFIC|FORMAT|TITLE)\b.*$)",
                QRegularExpression::CaseInsensitiveOption);
            typeName.remove(attributes);
            const auto base=typeName.section('(',0,0).trimmed().toUpper();
            if (base=="BYTE") typeName="BINARY";
            if (base=="VARBYTE") typeName="VARBINARY";
            if (base=="CHARACTER VARYING") typeName="VARCHAR";
        }
        const auto type = jdbcType(typeName);
        if (db2Function || derbyFunction || redshift) {
            static const QRegularExpression castType(R"(\A[A-Z][A-Z ]*(?:\([1-9][0-9]{0,9}(?:,[0-9]{1,10})?\))?\z)");
            const auto declaration = mode.type.toUpper();
            if (!mode.input || ((db2Function || derbyFunction) && mode.output) || !castType.match(declaration).hasMatch())
                fail("无法为所选例程安全生成参数类型转换。");
            placeholders << "CAST(? AS " + declaration + ")";
        } else placeholders << (skipped ? identifier(parameter.name, kind) + " => ?" : QString("?"));
        result.parameters << JdbcCallParameter{parameter.name,mode.type,type,mode.input,mode.output,
            mode.input && input.mode == JdbcRoutineArgumentMode::Value ? valueFor(input.text,type) : QVariant{}};
    }
    if (db2) {
        const auto count = definition.creationContext.value("db2ParameterCount");
        if (!count.isUndefined() && !count.isNull() && count.toInt(-1) != placeholders.size())
            fail("Db2 例程参数目录尚不完整或使用变长签名，请重新读取。");
    }
    if (db2Function) {
        const auto call = name + "(" + placeholders.join(", ") + ")";
        result.sql = db2FunctionType == "T" || db2FunctionType == "R" ?
            "SELECT * FROM TABLE(" + call + ") AS NDG_ROUTINE_RESULT" :
            db2FunctionType == "C" ? "SELECT " + call + " AS RESULT FROM SYSIBM.SYSDUMMY1" : "VALUES " + call;
        return result;
    }
    if (derbyFunction) {
        const auto call=name+"("+placeholders.join(", ")+")";
        result.sql=definition.creationContext.value("tableFunction").toBool()
            ? "SELECT * FROM TABLE("+call+") AS NDG_ROUTINE_RESULT" : "VALUES "+call;
        return result;
    }
    if (redshift) {
        result.sql=(node.kind=="function" ? "SELECT " : "CALL ")+name+
            "("+placeholders.join(", ")+")"+(node.kind=="function" ? " AS RESULT" : "");
        return result;
    }
    if ((node.kind == "function") != hasReturn) fail("函数缺少返回类型，请重新读取签名。");
    const auto call = name + "(" + placeholders.join(", ") + ")";
    if (kind == DatabaseKind::YashanDb)
        result.sql = "BEGIN " + (hasReturn ? QString("? := ") : QString{}) + call + "; END;";
    else if (xugu && !hasReturn)
        result.sql = "CALL " + call;
    else if (jdbcPsm)
        result.sql = hasReturn ? "{? = CALL "+call+"}" : "{CALL "+call+"}";
    else
        result.sql = hasReturn ? "{? = call " + call + "}" : "CALL " + call;
    return result;
}

QueryResult executeSunDbRoutineTrace(Database& db, const JdbcRoutineCall& call,
                                     const Cancellation& cancel) {
    const QueryLimits lineLimits{1, 16 * 1024, 8192};
    const auto enabled = db.executeJdbcCall("{CALL DBMS_OUTPUT.ENABLE(20000)}", {}, lineLimits, cancel);
    if (!enabled.error.isEmpty() || enabled.cancelled)
        return enabled;
    const auto disable = qScopeGuard([&] {
        if (cancel->load()) return;
        try { db.executeJdbcCall("{CALL DBMS_OUTPUT.DISABLE()}", {}, lineLimits, cancel); }
        catch (const std::exception&) {}
    });
    QueryResult result;
    try {
        result = db.executeJdbcCall(call.sql, call.parameters, {5000,16 * 1024 * 1024,1024 * 1024}, cancel);
    } catch (const std::exception& error) {
        result.error = QString::fromUtf8(error.what());
    }
    if (result.cancelled || cancel->load()) {
        result.cancelled = true;
        return result;
    }
    QueryResult output;
    output.columns = QStringList{"会话跟踪"};
    const QVector<JdbcCallParameter> parameters{
        {"LINE", "VARCHAR", 12, false, true, {}},
        {"STATUS", "NATIVE_INTEGER", 4, false, true, {}}
    };
    constexpr int maxLines = 500;
    try {
        for (int i = 0; i <= maxLines; ++i) {
            const auto line = db.executeJdbcCall("{CALL DBMS_OUTPUT.GET_LINE(?, ?)}", parameters, lineLimits, cancel);
            if (line.cancelled || cancel->load()) {
                result.cancelled = true;
                return result;
            }
            if (!line.error.isEmpty()) fail(line.error);
            if (line.cellTruncated || line.truncated || line.rows.size() != 1 || line.rows.front().size() != 2)
                fail("SUNDB 返回了不完整的追踪输出。");
            const auto& row = line.rows.front();
            bool valid = false;
            const int status = row[1].toInt(&valid);
            if (!valid || (status != 0 && status != 1))
                fail("SUNDB 返回了无效的追踪状态。");
            if (status == 1) break;
            if (i == maxLines) {
                output.truncated = true;
                break;
            }
            output.rows.append({row[0]});
        }
    } catch (const std::exception& error) {
        output.rows.append({QString("读取会话跟踪失败：") + QString::fromUtf8(error.what())});
    }
    result.moreResults.append(std::move(output));
    return result;
}

QueryResult executeTrinoRoutineTrial(Database& db, const SourceDefinition& definition,
                                     const JdbcRoutineCall& call, const Cancellation& cancel) {
    const auto statement=trinoRoutineTrialSql(definition);
    QVector<QVariant> bindings;
    for (const auto& parameter:call.parameters) bindings << parameter.value;
    QElapsedTimer timer;
    timer.start();
    QueryResult result;
    try {
        result=db.executeDefinition(statement,{1,2*1024*1024,1024*1024},cancel,bindings);
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
    }
    if (result.cancelled || cancel->load()) {
        result.cancelled=true;
        return result;
    }
    QueryResult diagnostics;
    diagnostics.columns=QStringList{"会话跟踪","值"};
    diagnostics.rows={{"函数参数签名",definition.node.key},
        {"调用方式","内联草稿（当前账号）"}, {"客户端耗时（ms）",timer.elapsed()},
        {"执行状态",result.error.isEmpty() ? "完成" : "错误"}};
    result.moreResults << std::move(diagnostics);
    return result;
}

QueryResult executeJdbcRoutine(const ConnectionProfile& profile, const SourceDefinition& definition,
                                 const QHash<int,JdbcRoutineArgument>& args, const Cancellation& cancel,
                                 bool trace, const QString& trialSql) {
    const bool db2 = profile.driver == DatabaseKind::Db2;
    const bool teradata = profile.driver == DatabaseKind::Teradata;
    const bool redshift = profile.driver == DatabaseKind::Redshift;
    const bool trino = profile.driver == DatabaseKind::Trino;
    const bool derby=profile.driver==DatabaseKind::Derby;
    if ((!trino && !derby && !usesSchemaOnlyJdbc(profile.driver) && !db2 && !teradata && !redshift && profile.driver!=DatabaseKind::SunDb && profile.driver!=DatabaseKind::Oscar && profile.driver!=DatabaseKind::XuguDb) || profile.readOnly || profile.http.enabled)
        fail("执行例程需要可写的 JDBC 连接。");
    if (trace && !supportsJdbcRoutineTrace(profile.driver))
        fail("此 JDBC 连接不支持例程会话跟踪。");
    if (trace && profile.driver == DatabaseKind::XuguDb &&
        (definition.node.key.isEmpty() || isSystemCatalogNode(profile.driver,definition.node)))
        fail("请重新读取具有明确对象 ID 的虚谷用户例程。");
    const auto call = jdbcRoutineCall(profile.driver, definition, args);
    auto connection = trino ? scopeDatabase(profile,definition.node) : profile;
    connection.advanced.initialSql.clear();
    if (teradata) connection.database=definition.node.database;
    const auto db = trace ? connectDebugDatabase(connection) : connectDatabase(connection);
    if (!teradata) applyQuerySchema(*db, connection, definition.node.schema, cancel);
    const auto current = readSourceDefinition(*db, profile, definition.node, cancel);
    if (trace && (current.sql != definition.sql || current.node.key != definition.node.key))
        fail("例程定义已变化，请重新读取后跟踪调用。");
    if (cancel->load()) {
        QueryResult result;
        result.cancelled = true;
        return result;
    }
    if (db2 && (current.creationContext.value("db2RoutineId") != definition.creationContext.value("db2RoutineId") ||
        current.creationContext.value("db2ModuleId") != definition.creationContext.value("db2ModuleId")))
        fail("Db2 例程或包已被替换，请重新读取。");
    if (jdbcRoutineCall(profile.driver, current, args).sql != call.sql || current.parameters.size() != definition.parameters.size())
        fail("例程签名已变化，请重新读取后调用。");
    for (int i = 0; i < current.parameters.size(); ++i) {
        const auto& now = current.parameters[i];
        const auto& before = definition.parameters[i];
        if (now.name != before.name || now.detail != before.detail ||
            now.tableProperties.value("defaulted") != before.tableProperties.value("defaulted"))
            fail("例程参数已变化，请重新读取后调用。");
    }
    if (trace && trino) {
        auto draft=current;
        if (!trialSql.isNull()) draft.sql=trialSql;
        return executeTrinoRoutineTrial(*db,draft,call,cancel);
    }
    if (trace && redshift)
        return executeRedshiftRoutineTrace(*db, current, call, cancel);
    if (trino || redshift || ((db2 || derby) && definition.node.kind == "function")) {
        QVector<QVariant> bound;
        for (const auto& parameter : call.parameters) bound << parameter.value;
        return db->executeBound(call.sql,bound,{5000,16 * 1024 * 1024,1024 * 1024},cancel);
    }
    if (trace && profile.driver == DatabaseKind::SunDb)
        return executeSunDbRoutineTrace(*db, call, cancel);
    return db->executeJdbcCall(call.sql, call.parameters, {5000,16 * 1024 * 1024,1024 * 1024}, cancel, trace);
}

bool supportsNativeMySqlRoutineCall(DatabaseKind kind) {
    return isMySqlFamily(kind) && kind != DatabaseKind::TiDB && kind != DatabaseKind::TdSql;
}

QString mysqlRoutineCallSql(DatabaseKind kind,const SourceDefinition& definition, const QHash<int,JdbcRoutineArgument>& args) {
    const auto call = mysqlCall(kind,definition,args);
    auto statements = call.setup;
    statements << call.invoke;
    if (!call.readOutputs.isEmpty()) statements << call.readOutputs;
    return statements.join(";\n") + ";";
}

QueryResult executeMySqlRoutine(const ConnectionProfile& profile, const SourceDefinition& definition,
                               const QHash<int,JdbcRoutineArgument>& args, const Cancellation& cancel) {
    if (!supportsNativeMySqlRoutineCall(profile.driver) || profile.readOnly || profile.http.enabled)
        fail("调用此例程需要可写的直连或 SSH 连接。");
    const auto call = mysqlCall(profile.driver,definition,args);
    auto target = scopeDatabase(profile,definition.node);
    target.advanced.initialSql.clear();
    const auto db = connectDatabase(target);
    const auto current = readSourceDefinition(*db,target,definition.node,cancel);
    if (!current.exists || current.sql != definition.sql || current.sqlMode != definition.sqlMode ||
        current.creationContext.value("memberSpecHash") != definition.creationContext.value("memberSpecHash") ||
        current.parameters.size() != definition.parameters.size())
        fail("例程定义已变化，请重新读取后调用。");
    for (int i = 0; i < current.parameters.size(); ++i) {
        if (current.parameters[i].name != definition.parameters[i].name ||
            current.parameters[i].detail != definition.parameters[i].detail ||
            current.parameters[i].tableProperties.value("defaulted") != definition.parameters[i].tableProperties.value("defaulted"))
            fail("例程参数已变化，请重新读取后调用。");
    }
    if (profile.driver == DatabaseKind::MariaDB || profile.driver == DatabaseKind::OceanBase ||
        profile.driver == DatabaseKind::PolarDbMySql || profile.driver == DatabaseKind::PolarDbX) {
        const auto mode = current.creationContext.value("packageSpecSqlMode").toString(current.sqlMode);
        if (!QRegularExpression("^[A-Z0-9_,]*$").match(mode).hasMatch()) fail("例程的 SQL 模式无法复用。");
        const auto result = db->executeBound("SET SESSION sql_mode=?", {mode.isEmpty() ? QStringLiteral("") : mode}, {1,8192,1024}, cancel);
        if (result.cancelled || cancel->load() || !result.error.isEmpty()) return result;
    }
    for (int i = 0; i < call.setup.size(); ++i) {
        const auto result = db->executeBound(call.setup[i], {call.values[i]}, {1,8192,1024}, cancel);
        if (result.cancelled || cancel->load() || !result.error.isEmpty()) return result;
    }
    constexpr QueryLimits limits{5000, 15 * 1024 * 1024, 1024 * 1024};
    auto result = db->execute(call.invoke, limits, cancel);
    if (!result.cancelled && !cancel->load() && result.error.isEmpty() && !call.readOutputs.isEmpty()) {
        auto outputs = db->execute(call.readOutputs, {1,1024 * 1024,1024 * 1024}, cancel);
        if (!outputs.error.isEmpty()) result.error = "例程已执行，读取输出参数失败：" + outputs.error;
        else if (outputs.cancelled) result.cancelled = true;
        else result.moreResults << std::move(outputs);
    }
    return result;
}

namespace {
constexpr auto sqlServer=DatabaseKind::SQLServer;

QString sqlServerType(const QString& name, int length, int precision, int scale) {
    const auto type=name.toLower();
    static const QSet<QString> fixed{"bit","tinyint","smallint","int","bigint","real","money","smallmoney",
                                    "uniqueidentifier","date","datetime","smalldatetime","xml","sql_variant"};
    if (fixed.contains(type)) return type;
    if (type=="float" && precision>=1 && precision<=53)
        return QString("float(%1)").arg(precision);
    if ((type=="decimal" || type=="numeric") && precision>=1 && precision<=38 && scale>=0 && scale<=precision)
        return QString("%1(%2,%3)").arg(type).arg(precision).arg(scale);
    if ((type=="datetime2" || type=="datetimeoffset" || type=="time") && scale>=0 && scale<=7)
        return QString("%1(%2)").arg(type).arg(scale);
    static const QSet<QString> strings{"varchar","nvarchar","char","nchar","binary","varbinary"};
    if (strings.contains(type)) {
        const auto size=type.startsWith('n')?length/2:length;
        if (length==-1 && (type=="varchar" || type=="nvarchar" || type=="varbinary")) return type+"(max)";
        if (size>=1 && size<=8000) return QString("%1(%2)").arg(type).arg(size);
    }
    return {};
}

struct SqlServerCall {
    QString sql, body, preview;
    QVector<QVariant> arguments;
};

SqlServerCall sqlServerCall(const SourceDefinition& definition, const QHash<int,JdbcRoutineArgument>& parameters) {
    const auto& node=definition.node;
    const auto kind=definition.creationContext.value("sqlServerModuleType").toString();
    const bool procedure=kind=="P" && node.kind=="procedure";
    const bool table=(kind=="IF" || kind=="TF") && node.kind=="function";
    const bool scalar=kind=="FN" && node.kind=="function";
    if (!definition.exists || (!procedure && !scalar && !table) || node.schema.isEmpty() ||
        node.object.isEmpty() || isSystemCatalogNode(sqlServer,node))
        fail("请选择有完整参数目录的 T-SQL 函数或过程。");
    const auto target=identifier(node.schema,sqlServer)+"."+identifier(node.object,sqlServer);
    static const QRegularExpression formal(R"(^@[\p{L}_][\p{L}\p{N}_@$#]{0,126}$)");
    static const QRegularExpression typeName(R"(^([a-z_]+)(?:\(([0-9]{1,4})(?:,([0-9]{1,2}))?\)|\(max\))?$)");
    QStringList declarations, bindTypes, args, outputs;
    SqlServerCall call;
    QStringList previewArgs;
    qsizetype bytes=0;
    for (int i=0;i<definition.parameters.size();++i) {
        const auto& field=definition.parameters[i];
        if (field.name=="RETURN") continue;
        if (args.size()>=256 || !formal.match(field.name).hasMatch())
            fail("例程参数名称或数量超出调用表单支持的范围。");
        const auto type=field.tableProperties.value("sqlServerType").toString();
        if (!typeName.match(type).hasMatch()) fail("参数 " + field.name + " 请通过原生 SQL 传入其专用类型。");
        const bool output=field.tableProperties.value("sqlServerOutput").toBool();
        const auto arg=parameters.value(i);
        const auto assign=procedure ? field.name+" = " : QString{};
        if (arg.mode==JdbcRoutineArgumentMode::Default) {
            if (output) fail("要读取输出参数，请选择值或 NULL。");
            args << assign+"DEFAULT";
            continue;
        }
        const auto variable="@nd_input_"+QString::number(call.arguments.size()+1);
        bindTypes << variable+" "+type;
        QVariant value;
        if (arg.mode==JdbcRoutineArgumentMode::Value) {
            bytes+=arg.text.toUtf8().size();
            if (bytes>4*1024*1024) fail("调用参数总计不能超过 4 MiB。");
            const auto base=type.section('(',0,0);
            int typeCode=12;
            if (base=="binary" || base=="varbinary") typeCode=-3;
            else if (base=="bit") typeCode=-7;
            else if (QStringList{"tinyint","smallint","int","bigint","money","smallmoney",
                                 "decimal","numeric","float","real"}.contains(base)) typeCode=3;
            value=valueFor(arg.text,typeCode);
            if (typeCode==-3 && value.toByteArray().isEmpty()) value=QByteArray("");
            if (typeCode!=-3 && value.toString().contains(QChar(0))) fail("调用参数不能包含空字符。");
        }
        auto previewValue=QString("NULL");
        if (value.isValid()) {
            if (value.userType()==QMetaType::QByteArray)
                previewValue="0x"+QString::fromLatin1(value.toByteArray().toHex());
            else
                previewValue="N'"+value.toString().replace("'", "''")+"'";
        }
        previewArgs << "DECLARE " + variable + " " + type + " = " + previewValue + ";";
        call.arguments << value;
        if (output) {
            if (!procedure) fail("函数签名含有异常的输出参数。");
            const auto local="@nd_output_"+QString::number(i+1);
            declarations << "DECLARE " + local + " " + type + " = " + variable + ";";
            args << assign + local + " OUTPUT";
            outputs << local + " AS " + identifier(field.name,sqlServer);
        } else args << assign+variable;
    }
    call.body="SET NOCOUNT ON;\n";
    if (!declarations.isEmpty()) call.body+=declarations.join('\n')+'\n';
    if (procedure) {
        call.body+="DECLARE @nd_return_code int;\nEXEC @nd_return_code = " + target +
            (args.isEmpty()?QString{}:" " + args.join(", ")) + ";\n";
        outputs.prepend("@nd_return_code AS [RETURN_CODE]");
        call.body+="SELECT " + outputs.join(", ") + ";";
    } else {
        call.body=(table?"SELECT * FROM ":"SELECT ") + target + "(" + args.join(", ") + ")" +
                  (scalar?" AS [result];":";");
    }
    call.preview=(previewArgs.isEmpty()?QString{}:previewArgs.join('\n')+'\n')+call.body;
    call.arguments.prepend(bindTypes.join(", "));
    call.arguments.prepend(call.body);
    call.sql="EXEC sys.sp_executesql ";
    QStringList markers;
    for (int i=0;i<call.arguments.size();++i) markers << "?";
    call.sql+=markers.join(", ");
    return call;
}
}

QVector<CatalogNode> readSqlServerRoutineParameters(Database& db, const CatalogNode& node,
                                                   const Cancellation& cancel) {
    const auto rows=db.executeBound("SELECT p.parameter_id,p.name,t.name,p.max_length,p.precision,p.scale,"
        "p.is_output,t.is_user_defined,t.is_table_type,p.has_default_value FROM sys.parameters p "
        "JOIN sys.types t ON t.user_type_id=p.user_type_id "
        "WHERE p.object_id=OBJECT_ID(CAST(? AS nvarchar(776))) ORDER BY p.parameter_id",
        {identifier(node.schema,sqlServer)+"."+identifier(node.object,sqlServer)},{257,1024*1024,4096},cancel);
    if (rows.cancelled || cancel->load()) fail("操作已停止。");
    if (!rows.error.isEmpty()) fail(rows.error);
    if (rows.truncated || rows.cellTruncated || rows.rows.size()>256) fail("例程参数目录不完整。");
    QVector<CatalogNode> result;
    for (const auto& row : rows.rows) {
        auto parameter=node;
        parameter.kind="parameter";
        parameter.expandable=false;
        const bool returns=row.value(0).toInt()==0;
        parameter.name=returns?"RETURN":row.value(1).toString();
        const bool output=!returns && row.value(6).toBool();
        const auto type=row.value(7).toBool() || row.value(8).toBool() ? QString{} :
            sqlServerType(row.value(2).toString(),row.value(3).toInt(),row.value(4).toInt(),row.value(5).toInt());
        parameter.detail=(returns?QString("RETURN "):output?"INOUT ":"IN ")+(type.isEmpty()?row.value(2).toString():type);
        parameter.tableProperties={{"sqlServerType",type},{"sqlServerOutput",output},
                                   {"defaulted",!returns && !output}};
        result << parameter;
    }
    return result;
}

QString sqlServerRoutineCallSql(const SourceDefinition& definition, const QHash<int,JdbcRoutineArgument>& args) {
    return sqlServerCall(definition,args).preview;
}

QueryResult executeSqlServerRoutine(const ConnectionProfile& profile, const SourceDefinition& definition,
                                    const QHash<int,JdbcRoutineArgument>& args, const Cancellation& cancel) {
    if (profile.driver!=sqlServer || profile.readOnly || profile.http.enabled)
        fail("调用需要可写的 SQL Server 直连或 SSH 连接。");
    const auto call=sqlServerCall(definition,args);
    auto target=scopeDatabase(profile,definition.node);
    target.advanced.initialSql.clear();
    const auto database=connectDatabase(target);
    const auto current=readSourceDefinition(*database,target,definition.node,cancel);
    if (!current.exists || current.sql!=definition.sql || current.creationContext!=definition.creationContext ||
        current.parameters.size()!=definition.parameters.size() ||
        !std::equal(current.parameters.cbegin(),current.parameters.cend(),definition.parameters.cbegin(),
            [](const CatalogNode& a, const CatalogNode& b) {
                return a.name==b.name && a.detail==b.detail && a.tableProperties==b.tableProperties;
            }))
        fail("例程或参数定义已变化，请重新读取后调用。");
    return database->executeBound(call.sql,call.arguments,{5000,15*1024*1024,1024*1024},cancel);
}
}
